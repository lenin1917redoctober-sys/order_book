#include "commands.hpp"
#include "order_book.hpp"
#include "spsc_queue.hpp"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

#ifdef __linux__
#include <pthread.h>
#include <sched.h>
#endif

using namespace hft;

namespace {

inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    _mm_pause();
#elif defined(__aarch64__)
    asm volatile("yield" ::: "memory");
#else
    std::this_thread::yield();
#endif
}

inline void pin_thread(int core_id) noexcept {
#ifdef __linux__
    if (core_id >= 0 && static_cast<unsigned>(core_id) < std::thread::hardware_concurrency()) {
        cpu_set_t cpuset;
        CPU_ZERO(&cpuset);
        CPU_SET(core_id, &cpuset);
        pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    }
#else
    (void)core_id;
#endif
}

inline std::int64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

void execute_command(OrderBook& book, const OrderCommand& cmd, std::vector<Trade>& trades) {
    trades.clear();
    switch (cmd.cmd) {
        case CommandType::Add:
            book.add_order(cmd.id, cmd.side, cmd.order_type, cmd.price, cmd.quantity, trades);
            break;
        case CommandType::Cancel:
            book.cancel_order(cmd.id);
            break;
        case CommandType::Amend:
            book.amend_order(cmd.id, cmd.quantity);
            break;
        case CommandType::Shutdown:
            break;
    }
}

void run_pipeline_test() {
    const std::vector<std::string> raw_feed = {
        "A,1,S,L,101,40",
        "A,2,S,L,101,30",
        "A,3,S,L,102,80",
        "A,4,B,L,100,60",
        "A,5,B,L,99,100",
        "A,6,B,L,102,100", // Забирает #1 (40), #2 (30) и 30 из #3
        "C,5",             // Отмена Bid 99
        "M,4,35"           // Уменьшение объёма #4 до 35
    };

    SPSCQueue<OrderCommand, 1024> queue;
    OrderBook book(90, 110, 1024);
    std::size_t total_trades = 0;

    std::jthread consumer([&]() {
        std::vector<Trade> trades;
        trades.reserve(16);
        OrderCommand cmd{};

        for (;;) {
            if (!queue.try_pop(cmd)) {
                cpu_relax();
                continue;
            }
            if (cmd.cmd == CommandType::Shutdown) {
                break;
            }
            execute_command(book, cmd, trades);
            total_trades += trades.size();
        }
    });

    std::jthread producer([&]() {
        OrderCommand cmd{};
        for (const auto& line : raw_feed) {
            const bool parsed = parse_csv_command(line, cmd);
            assert(parsed);
            (void)parsed;
            while (!queue.try_push(cmd)) {
                cpu_relax();
            }
        }

        OrderCommand stop{};
        stop.cmd = CommandType::Shutdown;
        while (!queue.try_push(stop)) {
            cpu_relax();
        }
    });

    producer.join();
    consumer.join();

    assert(total_trades == 3);
    assert(book.best_bid() == 100);
    assert(book.best_ask() == 102);
    assert(book.volume_at(Side::Buy, 100) == 35);
    assert(book.volume_at(Side::Sell, 102) == 50);
    assert(book.check_invariants());

    std::cout << "[OK] Multithreaded SPSC pipeline test passed.\n";
}

// Предварительно генерируем текстовый фид, чтобы ГСЧ не искажал замер пайплайна
std::vector<std::string> generate_synthetic_feed(std::size_t count) {
    std::vector<std::string> feed;
    feed.reserve(count);

    std::mt19937_64 rng(42);
    std::uniform_int_distribution<Price> price_dist(9'950, 10'050);
    std::uniform_int_distribution<Quantity> qty_dist(1, 500);
    std::uniform_int_distribution<int> action_dist(0, 99);

    std::vector<OrderId> active_ids;
    active_ids.reserve(count);
    OrderId next_id = 1;

    for (std::size_t i = 0; i < count; ++i) {
        const int action = action_dist(rng);
        if (i < 2'000 || action < 55 || active_ids.empty()) {
            const char side = (i % 2 == 0) ? 'B' : 'S';
            const Price p = (i < 2'000)
                                ? (side == 'B' ? 9'990 - static_cast<Price>(i % 30)
                                               : 10'010 + static_cast<Price>(i % 30))
                                : price_dist(rng);
            feed.push_back("A," + std::to_string(next_id) + "," + side + ",L," +
                           std::to_string(p) + "," + std::to_string(qty_dist(rng)));
            active_ids.push_back(next_id++);
        } else if (action < 85) {
            const std::size_t pos = rng() % active_ids.size();
            const OrderId id = active_ids[pos];
            active_ids[pos] = active_ids.back();
            active_ids.pop_back();
            feed.push_back("C," + std::to_string(id));
        } else if (action < 95) {
            const OrderId id = active_ids[rng() % active_ids.size()];
            feed.push_back("M," + std::to_string(id) + "," + std::to_string(qty_dist(rng)));
        } else {
            const char side = (action % 2 == 0) ? 'B' : 'S';
            feed.push_back("A," + std::to_string(next_id++) + "," + side + ",I," +
                           std::to_string(price_dist(rng)) + "," + std::to_string(qty_dist(rng)));
        }
    }
    return feed;
}

void run_pipeline_benchmark() {
    constexpr std::size_t kMessages = 200'000;
    const auto feed = generate_synthetic_feed(kMessages);

    SPSCQueue<OrderCommand, 65536> queue;
    OrderBook book(9'000, 11'000, 500'000);

    std::atomic<bool> consumer_ready{false};
    std::vector<std::int64_t> e2e_latencies_ns;
    e2e_latencies_ns.reserve(kMessages);

    std::size_t total_trades = 0;
    std::uint64_t push_spins = 0;
    std::uint64_t pop_spins = 0;

    std::jthread consumer([&]() {
        pin_thread(1);
        std::vector<Trade> trades;
        trades.reserve(64);
        OrderCommand cmd{};

        consumer_ready.store(true, std::memory_order_release);

        for (;;) {
            if (!queue.try_pop(cmd)) {
                ++pop_spins;
                cpu_relax();
                continue;
            }
            if (cmd.cmd == CommandType::Shutdown) {
                break;
            }

            execute_command(book, cmd, trades);
            const std::int64_t done_ns = now_ns();
            e2e_latencies_ns.push_back(done_ns - cmd.enqueue_ts_ns);
            total_trades += trades.size();
        }
    });

    std::int64_t t_start = 0;
    std::int64_t t_end = 0;

    std::jthread producer([&]() {
        pin_thread(0);
        while (!consumer_ready.load(std::memory_order_acquire)) {
            cpu_relax();
        }

        t_start = now_ns();

        OrderCommand cmd{};
        for (const auto& line : feed) {
            if (!parse_csv_command(line, cmd)) {
                continue;
            }
            cmd.enqueue_ts_ns = now_ns();
            while (!queue.try_push(cmd)) {
                ++push_spins;
                cpu_relax();
            }
        }

        OrderCommand stop{};
        stop.cmd = CommandType::Shutdown;
        while (!queue.try_push(stop)) {
            ++push_spins;
            cpu_relax();
        }
    });

    producer.join();
    consumer.join();
    t_end = now_ns();

    assert(book.check_invariants());
    assert(e2e_latencies_ns.size() == kMessages);

    std::sort(e2e_latencies_ns.begin(), e2e_latencies_ns.end());
    const double elapsed_sec = static_cast<double>(t_end - t_start) / 1e9;

    const auto p50  = e2e_latencies_ns[static_cast<std::size_t>(kMessages * 0.50)];
    const auto p99  = e2e_latencies_ns[static_cast<std::size_t>(kMessages * 0.99)];
    const auto p999 = e2e_latencies_ns[static_cast<std::size_t>(kMessages * 0.999)];

    std::cout << std::fixed << std::setprecision(2)
              << "\n2-Thread Pipeline Benchmark (" << kMessages << " msgs, " << total_trades << " trades):\n"
              << "  Throughput   : " << (kMessages / elapsed_sec) / 1e6 << " M msgs/sec\n"
              << "  E2E p50  lat : " << p50  << " ns (enqueue -> match done)\n"
              << "  E2E p99  lat : " << p99  << " ns\n"
              << "  E2E p99.9 lat: " << p999 << " ns\n"
              << "  Push spins   : " << push_spins << " (backpressure)\n"
              << "  Pop spins    : " << pop_spins  << " (consumer idle)\n";
}

} // namespace

int main() {
    run_pipeline_test();
    run_pipeline_benchmark();
    return 0;
}

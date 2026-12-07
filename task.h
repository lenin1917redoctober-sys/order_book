#pragma once

#include "commands.hpp"
#include "object_pool.hpp"
#include "order_book.hpp"
#include "spsc_queue.hpp"
#include "types.hpp"

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <istream>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace hft {

struct SessionStats {
    std::size_t processed_commands{0};
    std::size_t rejected_lines{0};
    std::size_t total_trades{0};
    std::optional<Price> best_bid{std::nullopt};
    std::optional<Price> best_ask{std::nullopt};
    std::size_t active_orders{0};
    std::int64_t p50_latency_ns{0};
    std::int64_t p99_latency_ns{0};
    std::int64_t p999_latency_ns{0};
    bool invariants_ok{true};
};

template <std::size_t QueueCapacity = 65536>
class MatchingEngineTask {
public:
    MatchingEngineTask(Price min_price, Price max_price, std::size_t max_orders)
        : book_(min_price, max_price, max_orders) {}

    // Запуск пайплайна на произвольной коллекции строк (vector<string>, span<string_view> и т.д.)
    template <std::ranges::input_range Range>
        requires std::convertible_to<std::ranges::range_reference_t<Range>, std::string_view>
    [[nodiscard]] SessionStats run_feed(const Range& lines) {
        return run_with_producer([&](auto& emit_line) {
            for (const auto& line : lines) {
                emit_line(std::string_view{line});
            }
        });
    }

    // Потоковое чтение команд из std::cin или std::ifstream
    [[nodiscard]] SessionStats run_stream(std::istream& in) {
        return run_with_producer([&](auto& emit_line) {
            std::string line;
            while (std::getline(in, line)) {
                emit_line(line);
            }
        });
    }

    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }

private:
    static inline void cpu_relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        _mm_pause();
#elif defined(__aarch64__)
        asm volatile("yield" ::: "memory");
#else
        std::this_thread::yield();
#endif
    }

    static inline std::int64_t now_ns() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void apply_command(const OrderCommand& cmd, std::vector<Trade>& trades) {
        trades.clear();
        switch (cmd.cmd) {
            case CommandType::Add:
                book_.add_order(cmd.id, cmd.side, cmd.order_type, cmd.price, cmd.quantity, trades);
                break;
            case CommandType::Cancel:
                book_.cancel_order(cmd.id);
                break;
            case CommandType::Amend:
                book_.amend_order(cmd.id, cmd.quantity);
                break;
            case CommandType::Shutdown:
                break;
        }
    }

    template <typename FeedFn>
    SessionStats run_with_producer(FeedFn&& feed_fn) {
        SPSCQueue<OrderCommand, QueueCapacity> queue;
        std::vector<std::int64_t> latencies_ns;
        std::size_t total_trades = 0;
        std::size_t rejected_lines = 0;

        std::jthread consumer([&]() {
            std::vector<Trade> trades;
            trades.reserve(64);
            OrderCommand cmd{};

            for (;;) {
                if (!queue.try_pop(cmd)) {
                    cpu_relax();
                    continue;
                }
                if (cmd.cmd == CommandType::Shutdown) {
                    break;
                }

                apply_command(cmd, trades);
                latencies_ns.push_back(now_ns() - cmd.enqueue_ts_ns);
                total_trades += trades.size();
            }
        });

        std::jthread producer([&]() {
            OrderCommand cmd{};
            auto emit_line = [&](std::string_view line) {
                if (!parse_csv_command(line, cmd)) {
                    ++rejected_lines;
                    return;
                }
                cmd.enqueue_ts_ns = now_ns();
                while (!queue.try_push(cmd)) {
                    cpu_relax();
                }
            };

            feed_fn(emit_line);

            OrderCommand stop{};
            stop.cmd = CommandType::Shutdown;
            while (!queue.try_push(stop)) {
                cpu_relax();
            }
        });

        producer.join();
        consumer.join();

        SessionStats stats{};
        stats.processed_commands = latencies_ns.size();
        stats.rejected_lines = rejected_lines;
        stats.total_trades = total_trades;
        stats.best_bid = book_.best_bid();
        stats.best_ask = book_.best_ask();
        stats.active_orders = book_.active_orders();
        stats.invariants_ok = book_.check_invariants();

        if (!latencies_ns.empty()) {
            std::sort(latencies_ns.begin(), latencies_ns.end());
            const std::size_t n = latencies_ns.size();
            stats.p50_latency_ns  = latencies_ns[static_cast<std::size_t>(static_cast<double>(n) * 0.50)];
            stats.p99_latency_ns  = latencies_ns[static_cast<std::size_t>(static_cast<double>(n) * 0.99)];
            stats.p999_latency_ns = latencies_ns[static_cast<std::size_t>(static_cast<double>(n) * 0.999)];
        }

        return stats;
    }

    OrderBook book_;
};

} // namespace hft

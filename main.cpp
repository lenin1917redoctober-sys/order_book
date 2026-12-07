#include "task.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace hft;

void run_tests() {
    std::vector<Trade> trades;
    OrderBook book(90, 110, 1024);

    // 1. Начальное наполнение стакана
    assert(book.add_order(1, Side::Sell, OrderType::Limit, 101, 40, trades));
    assert(book.add_order(2, Side::Sell, OrderType::Limit, 101, 30, trades));
    assert(book.add_order(3, Side::Sell, OrderType::Limit, 102, 80, trades));
    assert(book.add_order(4, Side::Buy,  OrderType::Limit, 100, 60, trades));
    assert(book.add_order(5, Side::Buy,  OrderType::Limit,  99, 100, trades));
    assert(trades.empty());
    assert(book.best_bid() == 100 && book.best_ask() == 101);
    assert(book.check_invariants());

    // 2. Агрессивная покупка 100 @ 102: должна забрать #1 (40), #2 (30) и 30 из #3
    assert(book.add_order(6, Side::Buy, OrderType::Limit, 102, 100, trades));
    assert(trades.size() == 3);
    assert(trades[0].sell_order_id == 1 && trades[0].price == 101 && trades[0].quantity == 40);
    assert(trades[1].sell_order_id == 2 && trades[1].price == 101 && trades[1].quantity == 30);
    assert(trades[2].sell_order_id == 3 && trades[2].price == 102 && trades[2].quantity == 30);
    assert(book.best_ask() == 102);
    assert(book.volume_at(Side::Sell, 102) == 50);
    assert(book.check_invariants());

    // 3. Отмена за O(1)
    assert(book.cancel_order(5));
    assert(!book.cancel_order(5)); // Повторная отмена вернёт false
    assert(book.volume_at(Side::Buy, 99) == 0);
    assert(book.check_invariants());

    // 4. Amend: уменьшение сохраняет приоритет, увеличение отправляет в хвост
    trades.clear();
    assert(book.add_order(7, Side::Buy, OrderType::Limit, 100, 20, trades));
    // Сейчас на уровне Bid 100 очередь: #4 (60) -> #7 (20)
    assert(book.amend_order(4, 30)); // Уменьшение: #4 остаётся первым
    assert(book.amend_order(4, 40)); // Увеличение: #4 теряет приоритет -> очередь #7 (20) -> #4 (40)
    assert(book.check_invariants());

    assert(book.add_order(8, Side::Sell, OrderType::IOC, 100, 25, trades));
    assert(trades.size() == 2);
    assert(trades[0].buy_order_id == 7 && trades[0].quantity == 20);
    assert(trades[1].buy_order_id == 4 && trades[1].quantity == 5);
    assert(book.volume_at(Side::Buy, 100) == 35);
    assert(book.check_invariants());

    // 5. IOC с остатком не оседает в стакане
    trades.clear();
    assert(book.add_order(9, Side::Buy, OrderType::IOC, 102, 100, trades));
    assert(trades.size() == 1 && trades[0].quantity == 50);
    assert(!book.best_ask().has_value());
    assert(book.volume_at(Side::Buy, 102) == 0);
    assert(book.check_invariants());

    // 6. Market-заявка выкупает доступный Bid и отбрасывает остаток
    trades.clear();
    assert(book.add_order(10, Side::Sell, OrderType::Market, 0, 50, trades));
    assert(trades.size() == 1 && trades[0].quantity == 35);
    assert(book.active_orders() == 0);
    assert(!book.best_bid().has_value());
    assert(book.check_invariants());

    // 7. Проверка фасадного класса MatchingEngineTask из task.h
    MatchingEngineTask<256> task(90, 110, 1024);
    const std::vector<std::string> sample_feed = {
        "A,1,S,L,101,40",
        "A,2,B,L,100,60",
        "A,3,B,L,101,25"
    };
    const SessionStats stats = task.run_feed(sample_feed);
    assert(stats.invariants_ok);
    assert(stats.processed_commands == 3);
    assert(stats.total_trades == 1);
    assert(stats.best_bid == 100 && stats.best_ask == 101);

    std::cout << "[OK] All unit tests and invariant checks passed.\n";
}

void run_benchmark() {
    constexpr std::size_t kOps = 200'000;
    OrderBook book(9'000, 11'000, 500'000);

    std::mt19937_64 rng(42);
    std::uniform_int_distribution<Price> price_dist(9'950, 10'050);
    std::uniform_int_distribution<Quantity> qty_dist(1, 500);
    std::uniform_int_distribution<int> action_dist(0, 99);

    std::vector<OrderId> active_ids;
    active_ids.reserve(kOps);

    std::vector<Trade> trades;
    trades.reserve(64);

    std::vector<std::int64_t> latencies_ns;
    latencies_ns.reserve(kOps);

    OrderId next_id = 1;
    std::size_t total_trades = 0;

    // Прогрев стакана
    for (int i = 0; i < 2'000; ++i) {
        const Side side = (i % 2 == 0) ? Side::Buy : Side::Sell;
        const Price p = (side == Side::Buy) ? 9'990 - (i % 30) : 10'010 + (i % 30);
        trades.clear();
        book.add_order(next_id, side, OrderType::Limit, p, qty_dist(rng), trades);
        active_ids.push_back(next_id++);
    }

    const auto total_start = std::chrono::steady_clock::now();

    for (std::size_t i = 0; i < kOps; ++i) {
        const int action = action_dist(rng);
        trades.clear();

        const auto t0 = std::chrono::steady_clock::now();
        if (action < 55 || active_ids.empty()) {
            // 55% — добавление Limit-заявки
            const Side side = (action % 2 == 0) ? Side::Buy : Side::Sell;
            book.add_order(next_id, side, OrderType::Limit, price_dist(rng), qty_dist(rng), trades);
            active_ids.push_back(next_id++);
        } else if (action < 85) {
            // 30% — отмена случайной заявки
            const std::size_t pos = rng() % active_ids.size();
            const OrderId id = active_ids[pos];
            active_ids[pos] = active_ids.back();
            active_ids.pop_back();
            book.cancel_order(id);
        } else if (action < 95) {
            // 10% — изменение объёма
            const OrderId id = active_ids[rng() % active_ids.size()];
            book.amend_order(id, qty_dist(rng));
        } else {
            // 5% — агрессивная IOC-заявка
            const Side side = (action % 2 == 0) ? Side::Buy : Side::Sell;
            book.add_order(next_id++, side, OrderType::IOC, price_dist(rng), qty_dist(rng), trades);
        }
        const auto t1 = std::chrono::steady_clock::now();

        latencies_ns.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        total_trades += trades.size();
    }

    const auto total_end = std::chrono::steady_clock::now();
    const double elapsed_sec =
        std::chrono::duration<double>(total_end - total_start).count();

    assert(book.check_invariants());
    std::sort(latencies_ns.begin(), latencies_ns.end());

    const auto p50  = latencies_ns[static_cast<std::size_t>(kOps * 0.50)];
    const auto p99  = latencies_ns[static_cast<std::size_t>(kOps * 0.99)];
    const auto p999 = latencies_ns[static_cast<std::size_t>(kOps * 0.999)];

    std::cout << std::fixed << std::setprecision(2)
              << "\nBenchmark (" << kOps << " ops, " << total_trades << " trades):\n"
              << "  Throughput : " << (kOps / elapsed_sec) / 1e6 << " M ops/sec\n"
              << "  p50  lat   : " << p50  << " ns\n"
              << "  p99  lat   : " << p99  << " ns\n"
              << "  p99.9 lat  : " << p999 << " ns\n";
}

int main() {
    run_tests();
    run_benchmark();
    return 0;
}

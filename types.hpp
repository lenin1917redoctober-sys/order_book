#pragma once

#include <cstdint>

namespace hft {

using OrderId  = std::uint64_t;
using Price    = std::int64_t;   // Цена в целых тиках (например, в центах)
using Quantity = std::uint32_t;

enum class Side : std::uint8_t {
    Buy,
    Sell
};

enum class OrderType : std::uint8_t {
    Limit,   // Good-Till-Cancelled (GTC)
    IOC,     // Immediate-Or-Cancel (остаток отменяется)
    Market   // По лучшим доступным ценам, остаток отменяется
};

struct Order {
    OrderId   id{0};
    Price     price{0};
    Quantity  quantity{0};
    Side      side{Side::Buy};

    // Интрузивный двусвязный список внутри PriceLevel
    Order* prev{nullptr};
    Order* next{nullptr};
};

struct Trade {
    OrderId  buy_order_id;
    OrderId  sell_order_id;
    Price    price;
    Quantity quantity;
};

} // namespace hft

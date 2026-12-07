#pragma once

#include "object_pool.hpp"
#include "types.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace hft {

struct PriceLevel {
    Order* head{nullptr};
    Order* tail{nullptr};
    std::uint64_t total_volume{0};
    std::size_t order_count{0};

    [[nodiscard]] bool empty() const noexcept { return head == nullptr; }

    void push_back(Order* order) noexcept {
        order->prev = tail;
        order->next = nullptr;
        if (tail) {
            tail->next = order;
        } else {
            head = order;
        }
        tail = order;
        total_volume += order->quantity;
        ++order_count;
    }

    void remove(Order* order) noexcept {
        if (order->prev) {
            order->prev->next = order->next;
        } else {
            head = order->next;
        }

        if (order->next) {
            order->next->prev = order->prev;
        } else {
            tail = order->prev;
        }

        order->prev = nullptr;
        order->next = nullptr;
        total_volume -= order->quantity;
        --order_count;
    }
};

class OrderBook {
public:
    static constexpr std::size_t kNoLevel = std::numeric_limits<std::size_t>::max();

    OrderBook(Price min_price, Price max_price, std::size_t max_orders)
        : min_price_(min_price),
          max_price_(max_price),
          num_levels_(validate_and_count_levels(min_price, max_price)),
          bids_(num_levels_),
          asks_(num_levels_),
          pool_(max_orders) {
        order_index_.reserve(max_orders);
    }

    // Возвращает false, если заявка отклонена (нулевой объём, дубль ID, выход за диапазон цен или нет места в пуле)
    bool add_order(OrderId id,
                   Side side,
                   OrderType type,
                   Price price,
                   Quantity quantity,
                   std::vector<Trade>& out_trades) {
        if (quantity == 0) {
            return false;
        }
        if (type != OrderType::Market && !is_valid_price(price)) {
            return false;
        }
        if (order_index_.contains(id)) {
            return false;
        }
        if (type == OrderType::Limit && pool_.available() == 0) {
            return false;
        }

        if (side == Side::Buy) {
            match_buy(id, type, price, quantity, out_trades);
        } else {
            match_sell(id, type, price, quantity, out_trades);
        }

        // Остаток помещаем в стакан только для GTC Limit-заявок
        if (quantity > 0 && type == OrderType::Limit) {
            Order* order = pool_.allocate();
            order->id = id;
            order->price = price;
            order->quantity = quantity;
            order->side = side;

            const std::size_t idx = price_to_index(price);
            if (side == Side::Buy) {
                bids_[idx].push_back(order);
                if (best_bid_idx_ == kNoLevel || idx > best_bid_idx_) {
                    best_bid_idx_ = idx;
                }
            } else {
                asks_[idx].push_back(order);
                if (best_ask_idx_ == kNoLevel || idx < best_ask_idx_) {
                    best_ask_idx_ = idx;
                }
            }
            order_index_.emplace(id, order);
        }

        return true;
    }

    // Отмена заявки за O(1) через прямой указатель в хэш-таблице
    bool cancel_order(OrderId id) noexcept {
        auto it = order_index_.find(id);
        if (it == order_index_.end()) {
            return false;
        }

        Order* order = it->second;
        const std::size_t idx = price_to_index(order->price);

        if (order->side == Side::Buy) {
            bids_[idx].remove(order);
            if (idx == best_bid_idx_ && bids_[idx].empty()) {
                update_best_bid_down();
            }
        } else {
            asks_[idx].remove(order);
            if (idx == best_ask_idx_ && asks_[idx].empty()) {
                update_best_ask_up();
            }
        }

        order_index_.erase(it);
        pool_.deallocate(order);
        return true;
    }

    // Изменение объёма заявки за O(1)
    bool amend_order(OrderId id, Quantity new_quantity) noexcept {
        if (new_quantity == 0) {
            return cancel_order(id);
        }

        auto it = order_index_.find(id);
        if (it == order_index_.end()) {
            return false;
        }

        Order* order = it->second;
        if (new_quantity == order->quantity) {
            return true;
        }

        const std::size_t idx = price_to_index(order->price);
        PriceLevel& level = (order->side == Side::Buy) ? bids_[idx] : asks_[idx];

        if (new_quantity < order->quantity) {
            // Уменьшение объёма сохраняет приоритет по времени
            level.total_volume -= (order->quantity - new_quantity);
            order->quantity = new_quantity;
        } else {
            // Увеличение объёма сбрасывает приоритет — переносим в хвост очереди
            level.remove(order);
            order->quantity = new_quantity;
            level.push_back(order);
        }
        return true;
    }

    [[nodiscard]] std::optional<Price> best_bid() const noexcept {
        if (best_bid_idx_ == kNoLevel) return std::nullopt;
        return index_to_price(best_bid_idx_);
    }

    [[nodiscard]] std::optional<Price> best_ask() const noexcept {
        if (best_ask_idx_ == kNoLevel) return std::nullopt;
        return index_to_price(best_ask_idx_);
    }

    [[nodiscard]] std::uint64_t volume_at(Side side, Price price) const noexcept {
        if (!is_valid_price(price)) return 0;
        const std::size_t idx = price_to_index(price);
        return (side == Side::Buy) ? bids_[idx].total_volume : asks_[idx].total_volume;
    }

    [[nodiscard]] std::size_t active_orders() const noexcept {
        return order_index_.size();
    }

    // Проверка структурных и рыночных инвариантов (для тестов)
    [[nodiscard]] bool check_invariants() const noexcept {
        if (best_bid_idx_ != kNoLevel && best_ask_idx_ != kNoLevel) {
            if (best_bid_idx_ >= best_ask_idx_) {
                return false; // Спред не может быть нулевым или отрицательным
            }
        }

        std::size_t expected_bid = kNoLevel;
        for (std::size_t i = num_levels_; i-- > 0;) {
            if (!bids_[i].empty()) {
                expected_bid = i;
                break;
            }
        }
        if (expected_bid != best_bid_idx_) return false;

        std::size_t expected_ask = kNoLevel;
        for (std::size_t i = 0; i < num_levels_; ++i) {
            if (!asks_[i].empty()) {
                expected_ask = i;
                break;
            }
        }
        if (expected_ask != best_ask_idx_) return false;

        std::size_t total_orders = 0;
        auto verify_side = [&](const std::vector<PriceLevel>& levels, Side side) -> bool {
            for (std::size_t idx = 0; idx < num_levels_; ++idx) {
                const auto& level = levels[idx];
                const Price expected_price = index_to_price(idx);
                std::uint64_t vol = 0;
                std::size_t count = 0;
                const Order* prev = nullptr;

                for (const Order* cur = level.head; cur != nullptr; cur = cur->next) {
                    if (cur->prev != prev) return false;
                    if (cur->quantity == 0) return false;
                    if (cur->side != side || cur->price != expected_price) return false;

                    auto it = order_index_.find(cur->id);
                    if (it == order_index_.end() || it->second != cur) return false;

                    vol += cur->quantity;
                    ++count;
                    prev = cur;
                }
                if (prev != level.tail) return false;
                if (vol != level.total_volume || count != level.order_count) return false;
                total_orders += count;
            }
            return true;
        };

        if (!verify_side(bids_, Side::Buy)) return false;
        if (!verify_side(asks_, Side::Sell)) return false;
        if (total_orders != order_index_.size()) return false;
        if (pool_.capacity() - pool_.available() != order_index_.size()) return false;

        return true;
    }

private:
    static std::size_t validate_and_count_levels(Price min_price, Price max_price) {
        if (min_price > max_price) {
            throw std::invalid_argument("min_price must be <= max_price");
        }
        return static_cast<std::size_t>(max_price - min_price) + 1;
    }

    [[nodiscard]] bool is_valid_price(Price price) const noexcept {
        return price >= min_price_ && price <= max_price_;
    }

    [[nodiscard]] std::size_t price_to_index(Price price) const noexcept {
        return static_cast<std::size_t>(price - min_price_);
    }

    [[nodiscard]] Price index_to_price(std::size_t idx) const noexcept {
        return min_price_ + static_cast<Price>(idx);
    }

    void update_best_bid_down() noexcept {
        if (best_bid_idx_ == kNoLevel) return;
        while (bids_[best_bid_idx_].empty()) {
            if (best_bid_idx_ == 0) {
                best_bid_idx_ = kNoLevel;
                return;
            }
            --best_bid_idx_;
        }
    }

    void update_best_ask_up() noexcept {
        if (best_ask_idx_ == kNoLevel) return;
        while (best_ask_idx_ < num_levels_ && asks_[best_ask_idx_].empty()) {
            ++best_ask_idx_;
        }
        if (best_ask_idx_ >= num_levels_) {
            best_ask_idx_ = kNoLevel;
        }
    }

    void match_buy(OrderId incoming_id,
                   OrderType type,
                   Price limit_price,
                   Quantity& remaining_qty,
                   std::vector<Trade>& out_trades) {
        while (remaining_qty > 0 && best_ask_idx_ != kNoLevel) {
            const Price ask_price = index_to_price(best_ask_idx_);
            if (type != OrderType::Market && ask_price > limit_price) {
                break;
            }

            PriceLevel& level = asks_[best_ask_idx_];
            while (remaining_qty > 0 && !level.empty()) {
                Order* resting = level.head;
                const Quantity traded = std::min(remaining_qty, resting->quantity);

                out_trades.push_back(Trade{incoming_id, resting->id, ask_price, traded});
                remaining_qty -= traded;

                if (traded == resting->quantity) {
                    level.remove(resting);
                    order_index_.erase(resting->id);
                    pool_.deallocate(resting);
                } else {
                    resting->quantity -= traded;
                    level.total_volume -= traded;
                }
            }

            if (level.empty()) {
                update_best_ask_up();
            }
        }
    }

    void match_sell(OrderId incoming_id,
                    OrderType type,
                    Price limit_price,
                    Quantity& remaining_qty,
                    std::vector<Trade>& out_trades) {
        while (remaining_qty > 0 && best_bid_idx_ != kNoLevel) {
            const Price bid_price = index_to_price(best_bid_idx_);
            if (type != OrderType::Market && bid_price < limit_price) {
                break;
            }

            PriceLevel& level = bids_[best_bid_idx_];
            while (remaining_qty > 0 && !level.empty()) {
                Order* resting = level.head;
                const Quantity traded = std::min(remaining_qty, resting->quantity);

                out_trades.push_back(Trade{resting->id, incoming_id, bid_price, traded});
                remaining_qty -= traded;

                if (traded == resting->quantity) {
                    level.remove(resting);
                    order_index_.erase(resting->id);
                    pool_.deallocate(resting);
                } else {
                    resting->quantity -= traded;
                    level.total_volume -= traded;
                }
            }

            if (level.empty()) {
                update_best_bid_down();
            }
        }
    }

    Price min_price_;
    Price max_price_;
    std::size_t num_levels_;

    std::vector<PriceLevel> bids_;
    std::vector<PriceLevel> asks_;
    std::size_t best_bid_idx_{kNoLevel};
    std::size_t best_ask_idx_{kNoLevel};

    ObjectPool<Order> pool_;
    std::unordered_map<OrderId, Order*> order_index_;
};

} // namespace hft

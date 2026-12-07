#pragma once

#include "types.hpp"

#include <charconv>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace hft {

enum class CommandType : std::uint8_t {
    Add,
    Cancel,
    Amend,
    Shutdown
};

struct OrderCommand {
    OrderId      id{0};
    Price        price{0};
    std::int64_t enqueue_ts_ns{0};
    Quantity     quantity{0};
    CommandType  cmd{CommandType::Add};
    Side         side{Side::Buy};
    OrderType    order_type{OrderType::Limit};
};

static_assert(std::is_trivially_copyable_v<OrderCommand>);
static_assert(sizeof(OrderCommand) == 32);

namespace detail {

inline std::string_view next_token(std::string_view& sv) noexcept {
    const std::size_t pos = sv.find(',');
    if (pos == std::string_view::npos) {
        const auto tok = sv;
        sv = {};
        return tok;
    }
    const auto tok = sv.substr(0, pos);
    sv.remove_prefix(pos + 1);
    return tok;
}

template <typename Int>
[[nodiscard]] bool parse_int(std::string_view tok, Int& out) noexcept {
    if (tok.empty()) return false;
    const char* begin = tok.data();
    const char* end = tok.data() + tok.size();
    const auto [ptr, ec] = std::from_chars(begin, end, out);
    return ec == std::errc{} && ptr == end;
}

} // namespace detail

[[nodiscard]] inline bool parse_csv_command(std::string_view line, OrderCommand& out) noexcept {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (line.empty()) return false;

    out = OrderCommand{};
    const auto kind = detail::next_token(line);
    if (kind.size() != 1) return false;

    switch (kind[0]) {
        case 'A': {
            out.cmd = CommandType::Add;
            if (!detail::parse_int(detail::next_token(line), out.id)) return false;

            const auto side_tok = detail::next_token(line);
            if (side_tok == "B") out.side = Side::Buy;
            else if (side_tok == "S") out.side = Side::Sell;
            else return false;

            const auto type_tok = detail::next_token(line);
            if (type_tok == "L") out.order_type = OrderType::Limit;
            else if (type_tok == "I") out.order_type = OrderType::IOC;
            else if (type_tok == "M") out.order_type = OrderType::Market;
            else return false;

            if (!detail::parse_int(detail::next_token(line), out.price)) return false;
            if (!detail::parse_int(detail::next_token(line), out.quantity)) return false;
            return true;
        }
        case 'C': {
            out.cmd = CommandType::Cancel;
            return detail::parse_int(detail::next_token(line), out.id);
        }
        case 'M': {
            out.cmd = CommandType::Amend;
            if (!detail::parse_int(detail::next_token(line), out.id)) return false;
            return detail::parse_int(detail::next_token(line), out.quantity);
        }
        default:
            return false;
    }
}

} // namespace hft

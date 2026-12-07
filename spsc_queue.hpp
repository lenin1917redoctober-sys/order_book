#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <type_traits>
#include <vector>

namespace hft {

inline constexpr std::size_t kCacheLineSize = 64;

template <typename T, std::size_t Capacity>
class SPSCQueue {
    static_assert(Capacity >= 2 && std::has_single_bit(Capacity),
                  "SPSCQueue Capacity must be a power of 2 and >= 2");
    static_assert(std::is_trivially_copyable_v<T>,
                  "SPSCQueue element type must be trivially copyable");

public:
    SPSCQueue() : buffer_(Capacity) {}

    SPSCQueue(const SPSCQueue&) = delete;
    SPSCQueue& operator=(const SPSCQueue&) = delete;
    SPSCQueue(SPSCQueue&&) = delete;
    SPSCQueue& operator=(SPSCQueue&&) = delete;

    // Вызывается строго из потока-производителя (Producer)
    [[nodiscard]] bool try_push(const T& item) noexcept {
        const std::size_t write = write_idx_.load(std::memory_order_relaxed);

        if (write - read_idx_cache_ == Capacity) {
            read_idx_cache_ = read_idx_.load(std::memory_order_acquire);
            if (write - read_idx_cache_ == Capacity) {
                return false; // Очередь заполнена
            }
        }

        buffer_[write & kMask] = item;
        write_idx_.store(write + 1, std::memory_order_release);
        return true;
    }

    // Вызывается строго из потока-потребителя (Consumer)
    [[nodiscard]] bool try_pop(T& out) noexcept {
        const std::size_t read = read_idx_.load(std::memory_order_relaxed);

        if (read == write_idx_cache_) {
            write_idx_cache_ = write_idx_.load(std::memory_order_acquire);
            if (read == write_idx_cache_) {
                return false; // Очередь пуста
            }
        }

        out = buffer_[read & kMask];
        read_idx_.store(read + 1, std::memory_order_release);
        return true;
    }

    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    static constexpr std::size_t kMask = Capacity - 1;

    // Буфер выделяется один раз в куче, чтобы не переполнять стек при больших Capacity
    alignas(kCacheLineSize) std::vector<T> buffer_;

    // Кэш-линия производителя
    alignas(kCacheLineSize) std::atomic<std::size_t> write_idx_{0};
    std::size_t read_idx_cache_{0};

    // Кэш-линия потребителя
    alignas(kCacheLineSize) std::atomic<std::size_t> read_idx_{0};
    std::size_t write_idx_cache_{0};
};

} // namespace hft

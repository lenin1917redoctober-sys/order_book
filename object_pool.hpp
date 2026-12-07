#pragma once

#include <cstddef>
#include <stdexcept>
#include <vector>

namespace hft {

template <typename T>
class ObjectPool {
public:
    explicit ObjectPool(std::size_t capacity)
        : storage_(capacity), free_list_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("ObjectPool capacity must be > 0");
        }
        // Заполняем в обратном порядке, чтобы первые выделения шли по порядку 0, 1, 2...
        for (std::size_t i = 0; i < capacity; ++i) {
            free_list_[i] = capacity - 1 - i;
        }
    }

    // Запрещаем копирование и перемещение, чтобы указатели на элементы не инвалидировались
    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;
    ObjectPool(ObjectPool&&) = delete;
    ObjectPool& operator=(ObjectPool&&) = delete;

    [[nodiscard]] T* allocate() noexcept {
        if (free_list_.empty()) {
            return nullptr;
        }
        const std::size_t idx = free_list_.back();
        free_list_.pop_back();
        return &storage_[idx];
    }

    void deallocate(T* ptr) noexcept {
        if (!ptr) {
            return;
        }
        const std::size_t idx = static_cast<std::size_t>(ptr - storage_.data());
        free_list_.push_back(idx);
    }

    [[nodiscard]] std::size_t available() const noexcept { return free_list_.size(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return storage_.size(); }

private:
    std::vector<T> storage_;
    std::vector<std::size_t> free_list_;
};

} // namespace hft

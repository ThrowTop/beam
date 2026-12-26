#pragma once
// Reads and writes the messages between two PCs. Everything read here can come from somebody hostile:
// a read past the end gives zeros and clears complete(), and never touches memory outside the message.

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "files.h"

namespace beam {

class Writer {
public:
    template <class Type> explicit Writer(Type type) { bytes_.push_back(uint8_t(type)); }
    Writer& u8(uint8_t value) { return number(value, 1); }
    Writer& u16(uint16_t value) { return number(value, 2); }
    Writer& u64(uint64_t value) { return number(value, 8); }
    Writer& bytes(const void* data, size_t size) {
        const auto* begin = static_cast<const uint8_t*>(data);
        bytes_.insert(bytes_.end(), begin, begin + size);
        return *this;
    }
    Writer& text(std::string_view text) { return bytes(text.data(), text.size()); }
    const std::vector<uint8_t>& data() const { return bytes_; }

private:
    Writer& number(uint64_t value, int size) {
        for (int i = 0; i < size; ++i) bytes_.push_back(uint8_t(value >> (8 * i)));
        return *this;
    }
    std::vector<uint8_t> bytes_;
};

class Reader {
public:
    explicit Reader(std::span<const uint8_t> rest) : rest_(rest) {}
    uint8_t u8() { return uint8_t(number(1)); }
    uint16_t u16() { return uint16_t(number(2)); }
    uint64_t u64() { return number(8); }
    Hash hash() {
        Hash value{};
        const auto from = take(value.size());
        std::copy(from.begin(), from.end(), value.begin());
        return value;
    }
    std::string text(size_t size) {
        const auto from = take(size);
        return {from.begin(), from.end()};
    }
    std::string text() { return text(rest_.size()); }
    std::span<const uint8_t> rest() const { return rest_; }
    bool more() const { return ok_ && !rest_.empty(); }
    bool complete() const { return ok_ && rest_.empty(); }

private:
    std::span<const uint8_t> take(size_t count) {
        if (!ok_ || rest_.size() < count) {
            ok_ = false;
            return {};
        }
        const auto taken = rest_.first(count);
        rest_ = rest_.subspan(count);
        return taken;
    }
    uint64_t number(size_t size) {
        uint64_t value = 0;
        int shift = 0;
        for (const uint8_t byte : take(size)) value |= uint64_t(byte) << shift, shift += 8;
        return value;
    }
    std::span<const uint8_t> rest_;
    bool ok_ = true;
};

}  // namespace beam

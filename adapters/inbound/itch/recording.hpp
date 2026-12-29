// One instrument's recorded day in Nasdaq's binary file format (two length bytes, then the message), held in memory.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"

namespace qa::itch {

class Recording {
public:
    Recording() = default;
    explicit Recording(const std::filesystem::path& file) {
        std::ifstream in(file, std::ios::binary);
        if (!in) throw std::runtime_error("cannot open " + file.string());
        data_.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        stop_at_damage();
    }

    [[nodiscard]] std::size_t bytes() const noexcept { return data_.size(); }
    [[nodiscard]] bool done() const noexcept { return pos_ == data_.size(); }
    // Exchange time of the next message, in nanoseconds since midnight. Only while !done().
    [[nodiscard]] std::int64_t next_ts() const noexcept { return static_cast<std::int64_t>(be48(message() + 5)); }

    template <class Source>
    void feed_next(Source& to) {
        const std::size_t len = length();
        to.on_message(message(), len);
        pos_ += 2 + len;
        stop_at_damage();
    }

private:
    static constexpr std::size_t kHeader = 11;  // type, locate, tracking number, timestamp

    [[nodiscard]] std::size_t length() const noexcept { return be16(data_.data() + pos_); }
    [[nodiscard]] const std::uint8_t* message() const noexcept { return data_.data() + pos_ + 2; }
    // A cut or impossible message ends the recording: nothing after it can be trusted.
    void stop_at_damage() noexcept {
        if (pos_ + 2 > data_.size() || length() < kHeader || pos_ + 2 + length() > data_.size()) pos_ = data_.size();
    }

    std::vector<std::uint8_t> data_;
    std::size_t pos_{0};
};

}  // namespace qa::itch

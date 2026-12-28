// Is the warm path alive? It owns firm-wide risk and the operators' controls, so the engine must not quote
// without it. Its event loop stamps a value on the control ring many times a second; this class only looks at
// whether that value keeps changing, measured on the engine's own monotonic clock. Clock steps, a stamp left
// behind by a dead process and a stall of the engine itself therefore cannot fool it.
//
//   Waiting -> Up     first change seen since the engine started
//   Up      -> Lost   no change for the timeout; the engine trips the kill switch
//   Lost    -> Up     the stamp moves again; quoting does NOT resume, a person re-arms
#pragma once

#include <cstdint>

namespace qa {

class WarmWatchdog {
public:
    enum class State { Waiting, Up, Lost };
    enum class Change { None, Connected, Lost, Back };

    WarmWatchdog(std::int64_t timeout_ns, std::int64_t beat_at_start) : timeout_ns_(timeout_ns), last_beat_(beat_at_start) {}

    Change update(std::int64_t beat, std::int64_t mono_ns) noexcept {
        if (beat != last_beat_) {
            last_beat_ = beat;
            changed_at_ = mono_ns;
            const State was = state_;
            state_ = State::Up;
            return was == State::Up ? Change::None : was == State::Waiting ? Change::Connected : Change::Back;
        }
        if (state_ == State::Up && mono_ns - changed_at_ > timeout_ns_) { state_ = State::Lost; return Change::Lost; }
        return Change::None;
    }
    [[nodiscard]] State state() const noexcept { return state_; }

private:
    std::int64_t timeout_ns_;
    std::int64_t last_beat_;
    std::int64_t changed_at_{0};
    State state_{State::Waiting};
};

}  // namespace qa

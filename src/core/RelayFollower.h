#pragma once

#include <atomic>
#include <cstdint>

namespace tplink {

// Decides when a plug's sequence channel switches the plug.
//
// A start channel means the sequence owns the plug. A channel value of 127 or
// more means ON; below 127 means OFF. On the first value after construction or
// reset(), the state is always sent (even OFF). After that the plug is switched
// only when the ON/OFF state changes.
//
// reset() is called when a playlist starts, so its first frame sends the plug's
// state even if it has not changed: a switch-off the sender gave up on is sent
// again. cancelReset() is called when a playlist stops, so a playlist that sent
// no frame leaves nothing to send once nothing plays (it could undo a press).
// Both run on another thread than onValue(), hence the atomic.
class RelayFollower {
public:
    enum class Action : uint8_t { None, SwitchOn, SwitchOff };

    static constexpr uint8_t kOnThreshold = 127;

    Action onValue(uint8_t value) noexcept {
        const State now = value >= kOnThreshold ? State::On : State::Off;
        const bool resend = m_resend.load() && m_resend.exchange(false);
        if (now == m_state && !resend) {
            return Action::None;
        }
        m_state = now;
        return now == State::On ? Action::SwitchOn : Action::SwitchOff;
    }

    // Resets so the next onValue() always sends, even if the channel is 0.
    void reset() noexcept { m_resend.store(true); }

    // Takes back a reset() that no value has used yet.
    void cancelReset() noexcept { m_resend.store(false); }

    // True once at least one value has been sent.
    bool hasSent() const noexcept { return m_state != State::NeedsSend; }

private:
    enum class State : uint8_t { NeedsSend, On, Off };
    State m_state = State::NeedsSend;
    std::atomic<bool> m_resend{false};
};

}  // namespace tplink

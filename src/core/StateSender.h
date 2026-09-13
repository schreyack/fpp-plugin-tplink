#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

namespace tplink {

// The one sender a device has for sequence control, generalised over state
// type. RelaySender (bool) and the light sender (LightColour) are both
// instantiations of this template.
//
// It owns a single thread that does all of this device's sequence I/O, so
// sends never overlap and never land out of order. The frame thread hands it a
// desired state with request(): a brief lock, a copy and a wake-up, with no
// allocation and no network I/O. The sender always sends the newest desired
// state, so states superseded while a send was in flight are skipped.
//
// A failed send is retried after a delay that starts at Timing::firstRetry and
// doubles up to Timing::maxRetry. Retrying stops once Timing::giveUpAfter has
// passed since that state was requested: the state is abandoned, never counted
// as delivered, and the sender waits for a newer request. A newer request ends
// any wait at once, is sent straight away, and starts again from the first
// retry delay with a window of its own.
//
// Every atomic here is 32-bit, so the tracking stays lock-free on all the ARM
// boards FPP runs on.
template<typename State>
class StateSender {
public:
    // Sends the state to the device; runs only on the sender thread. Returns
    // true when the device acknowledged. `stop` turns true when the sender is
    // told to stop, and slow I/O should give up when it does.
    using SendFn = std::function<bool(State const& state, std::atomic<bool> const& stop)>;

    // Called on the sender thread, once for each abandoned state, with how many
    // tries it had and the window they were made in.
    using GiveUpFn = std::function<void(State const& state, unsigned tries, std::chrono::milliseconds window)>;

    struct Timing {
        std::chrono::milliseconds firstRetry{250};
        std::chrono::milliseconds maxRetry{8000};
        std::chrono::milliseconds giveUpAfter{std::chrono::minutes(2)};
    };

    struct Stats {
        uint64_t attempts;
        uint64_t delivered;
        uint64_t failed;
        uint64_t abandoned;
    };

    // Tries after 250 ms, 500 ms, 1 s, 2 s, 4 s, then every 8 s, for up to 2 minutes.
    static Timing defaultTiming() { return Timing{}; }

    StateSender(SendFn send, Timing timing, GiveUpFn onGiveUp = GiveUpFn())
        : m_send(std::move(send)), m_timing(timing), m_onGiveUp(std::move(onGiveUp)) {
        if (m_timing.firstRetry < std::chrono::milliseconds(1)) {
            m_timing.firstRetry = std::chrono::milliseconds(1);
        }
        if (m_timing.maxRetry < m_timing.firstRetry) {
            m_timing.maxRetry = m_timing.firstRetry;
        }
        // The 32-bit request time only measures up to 49 days.
        m_timing.giveUpAfter = std::clamp<std::chrono::milliseconds>(
            m_timing.giveUpAfter, std::chrono::milliseconds(0), std::chrono::hours(24));
    }

    ~StateSender() { stop(); }

    StateSender(StateSender const&) = delete;
    StateSender& operator=(StateSender const&) = delete;

    // Starts the sender thread. Throws std::system_error if it cannot.
    void start() {
        if (m_thread.joinable()) {
            return;
        }
        m_stop.store(false);
        m_thread = std::thread(&StateSender::run, this);
    }

    // Frame thread: asks for the device to be set to this state.
    void request(State const& state) {
        // The time goes in before the generation, so the sender, which reads
        // the generation first, never pairs a request with an older request's
        // time.
        m_requestedAtMs.store(steadyMs());
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_state = state;
            uint32_t gen = m_generation.load() + 1;
            if (gen == 0) gen = 1;  // skip 0: "nothing requested"
            m_generation.store(gen);
        }
        m_wake.notify_one();
    }

    // Tells the sender to stop without waiting for it. An exchange in flight
    // sees `stop` turn true.
    void requestStop() {
        m_stop.store(true);
        wake();
    }

    // Stops the sender and waits for its thread. Safe to call more than once.
    void stop() {
        requestStop();
        if (m_thread.joinable() && m_thread.get_id() != std::this_thread::get_id()) {
            m_thread.join();
        }
    }

    // True when nothing is left to send: the newest request was delivered or
    // abandoned, or nothing has been requested.
    bool idle() const {
        const uint32_t gen = m_generation.load();
        return gen == 0 || gen == m_deliveredGen.load() || gen == m_abandonedGen.load();
    }

    // True when the newest request was abandoned.
    bool gaveUp() const {
        const uint32_t gen = m_generation.load();
        return gen != 0 && gen == m_abandonedGen.load();
    }

    Stats stats() const {
        return Stats{m_attempts.load(), m_delivered.load(), m_failed.load(), m_abandoned.load()};
    }

private:
    using Clock = std::chrono::steady_clock;

    static uint32_t steadyMs() {
        return static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now().time_since_epoch()).count());
    }

    bool pending() const {
        const uint32_t gen = m_generation.load();
        return gen != 0 && gen != m_deliveredGen.load() && gen != m_abandonedGen.load();
    }

    void wake() {
        { std::lock_guard<std::mutex> lock(m_mutex); }
        m_wake.notify_one();
    }

    bool attempt(State const& state) {
        m_attempts.fetch_add(1);
        bool ok = false;
        try {
            ok = m_send && m_send(state, m_stop);
        } catch (...) {
            ok = false;
        }
        (ok ? m_delivered : m_failed).fetch_add(1);
        return ok;
    }

    void abandon(std::unique_lock<std::mutex>& lock, uint32_t gen, State const& state, unsigned tries) {
        m_abandonedGen.store(gen);
        m_abandoned.fetch_add(1);
        if (!m_onGiveUp) {
            return;
        }
        lock.unlock();
        try {
            m_onGiveUp(state, tries, m_timing.giveUpAfter);
        } catch (...) {
        }
        lock.lock();
    }

    void run() {
        uint32_t currentGen = 0;
        State currentState{};
        Clock::time_point giveUpAt;
        auto retryDelay = m_timing.firstRetry;
        unsigned tries = 0;

        std::unique_lock<std::mutex> lock(m_mutex);
        for (;;) {
            m_wake.wait(lock, [this] { return m_stop.load() || pending(); });
            if (m_stop.load()) {
                return;
            }

            const uint32_t gen = m_generation.load();
            if (gen != currentGen) {
                // A newer request: a window of its own, measured from when it
                // was requested, and the first retry delay again.
                currentGen = gen;
                currentState = m_state;
                const uint32_t requestedAt = m_requestedAtMs.load();
                const auto sinceRequested =
                    std::chrono::milliseconds(steadyMs() - requestedAt);
                giveUpAt = Clock::now() - sinceRequested + m_timing.giveUpAfter;
                retryDelay = m_timing.firstRetry;
                tries = 0;
            }

            lock.unlock();
            const bool ok = attempt(currentState);
            lock.lock();
            ++tries;

            if (ok) {
                m_deliveredGen.store(currentGen);
                continue;
            }

            // Wait before trying again, but never past the end of the window.
            // A newer request or a stop ends the wait at once.
            const bool interrupted = m_wake.wait_until(
                lock, std::min(Clock::now() + retryDelay, giveUpAt),
                [this, currentGen] {
                    return m_stop.load() || m_generation.load() != currentGen;
                });
            if (interrupted) {
                continue;
            }
            if (Clock::now() >= giveUpAt) {
                abandon(lock, currentGen, currentState, tries);
                continue;
            }
            retryDelay = std::min(retryDelay * 2, m_timing.maxRetry);
        }
    }

    SendFn m_send;
    Timing m_timing;
    GiveUpFn m_onGiveUp;

    // A generation counter bumped on each request(). 0 means nothing has been
    // requested yet.
    std::atomic<uint32_t> m_generation{0};
    // When the newest request was made: the steady clock in milliseconds, cut
    // to 32 bits. Differences stay right for 49 days.
    std::atomic<uint32_t> m_requestedAtMs{0};
    // The generations most recently delivered and abandoned.
    std::atomic<uint32_t> m_deliveredGen{0};
    std::atomic<uint32_t> m_abandonedGen{0};
    std::atomic<bool> m_stop{false};

    std::atomic<uint32_t> m_attempts{0};
    std::atomic<uint32_t> m_delivered{0};
    std::atomic<uint32_t> m_failed{0};
    std::atomic<uint32_t> m_abandoned{0};

    std::mutex m_mutex;
    std::condition_variable m_wake;
    std::thread m_thread;
    State m_state{};  // protected by m_mutex
};

}  // namespace tplink

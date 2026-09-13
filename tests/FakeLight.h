#pragma once

// A fake light for testing the sender. Records every colour it receives and
// can be made slow to simulate a slow or unreachable device.

#include "LightColour.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

class FakeLight {
public:
    struct ColourRecord {
        tplink::LightColour colour;
        std::chrono::steady_clock::time_point at;
    };

    // Returns a send function for StateSender<LightColour>.
    std::function<bool(tplink::LightColour const& colour,
                       std::atomic<bool> const& stop)>
    sendFn() {
        return [this](tplink::LightColour const& colour,
                      std::atomic<bool> const& stop) {
            return send(colour, stop);
        };
    }

    void setReplyDelay(std::chrono::milliseconds delay) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_replyDelay = delay;
    }

    void setFail(bool fail) { m_fail.store(fail); }

    std::vector<ColourRecord> colours() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_colours;
    }

    size_t colourCount() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_colours.size();
    }

    tplink::LightColour lastColour() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_colours.empty() ? tplink::LightColour{} : m_colours.back().colour;
    }

    // Returns the maximum number of send calls that were executing at the same
    // time. Should be 1 when the sender is working correctly.
    int maxOverlapping() const { return m_maxOverlapping.load(); }

private:
    bool send(tplink::LightColour const& colour,
              std::atomic<bool> const& stop) {
        int overlap = ++m_inFlight;
        int prev = m_maxOverlapping.load();
        while (overlap > prev && !m_maxOverlapping.compare_exchange_weak(prev, overlap)) {}

        std::chrono::milliseconds delay;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            delay = m_replyDelay;
        }

        if (delay.count() > 0) {
            // Sleep in short increments so stop is checked.
            auto deadline = std::chrono::steady_clock::now() + delay;
            while (std::chrono::steady_clock::now() < deadline && !stop.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }

        bool ok = !m_fail.load() && !stop.load();
        if (ok) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_colours.push_back(ColourRecord{colour,
                                             std::chrono::steady_clock::now()});
        }
        --m_inFlight;
        return ok;
    }

    mutable std::mutex m_mutex;
    std::vector<ColourRecord> m_colours;
    std::chrono::milliseconds m_replyDelay{0};
    std::atomic<bool> m_fail{false};
    std::atomic<int> m_inFlight{0};
    std::atomic<int> m_maxOverlapping{0};
};

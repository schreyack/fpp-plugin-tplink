// Light sender tests: a fake light that records colours and can be made slow,
// exercising the sender's ordering, overlap, blocking, retry and shutdown
// guarantees. Run alongside the existing switch tests.

#include "TestHarness.h"
#include "FakeLight.h"

#include "LightColour.h"
#include "StateSender.h"

#include <thread>

using tplink::LightColour;
using LightSender = tplink::StateSender<LightColour>;

// Helpers ---------------------------------------------------------------

static bool waitLightIdle(LightSender const& sender, std::chrono::milliseconds timeout) {
    return waitUntil([&] { return sender.idle(); }, timeout);
}

// ---- The old code's defect: detached threads can overlap and reorder ----

// Simulates what BaseLight::SendData used to do: start a new detached thread
// for every colour change. With a slow light, sends overlap and the last
// colour to land is unpredictable.
static void sendOldWay(FakeLight& light, LightColour colour) {
    static std::atomic<bool> dummy{false};
    std::thread t([&light, colour]() { light.sendFn()(colour, dummy); });
    t.detach();
}

void testOldCodeOverlapsAndReorders() {
    FakeLight light;
    light.setReplyDelay(40ms);

    // Five rapid colour changes: red, green, blue, yellow, white.
    const LightColour colours[] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {255, 255, 255}};
    for (auto const& c : colours) {
        sendOldWay(light, c);
        std::this_thread::sleep_for(5ms);
    }
    std::this_thread::sleep_for(500ms);  // wait for all detached threads

    auto records = light.colours();
    note("old code: " + std::to_string(records.size()) + " sends landed, " +
         "max overlapping: " + std::to_string(light.maxOverlapping()));
    // The old code starts 5 threads, all of which overlap.
    CHECK(light.maxOverlapping() > 1);
    // With overlap, all 5 land (none superseded), and order is not guaranteed.
    CHECK_EQ(records.size(), size_t{5});
}

// ---- The new code: one sender, newest colour wins ----

void testRapidColoursDeliverTheNewest() {
    FakeLight light;
    light.setReplyDelay(40ms);

    LightSender sender(light.sendFn(), LightSender::defaultTiming());
    sender.start();

    const LightColour colours[] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {255, 255, 255}};
    for (auto const& c : colours) {
        sender.request(c);
        std::this_thread::sleep_for(5ms);
    }
    CHECK(waitLightIdle(sender, 3000ms));
    std::this_thread::sleep_for(200ms);

    auto records = light.colours();
    std::string coloursText = "sender: " + std::to_string(records.size()) +
                              " sends, max overlapping: " +
                              std::to_string(light.maxOverlapping()) + ", last:";
    if (!records.empty()) {
        auto const& last = records.back().colour;
        coloursText += " (" + std::to_string(last.r) + "," +
                       std::to_string(last.g) + "," + std::to_string(last.b) + ")";
    }
    note(coloursText);
    // The sender supersedes intermediate colours: fewer sends than requests.
    CHECK(records.size() <= 5);
    CHECK(records.size() >= 1);
    // The last colour delivered is white (the newest).
    CHECK(records.back().colour == (LightColour{255, 255, 255}));
    // No two sends overlapped.
    CHECK_EQ(light.maxOverlapping(), 1);

    sender.stop();
}

void testNoTwoDeliveriesOverlap() {
    FakeLight light;
    light.setReplyDelay(20ms);

    LightSender sender(light.sendFn(), LightSender::defaultTiming());
    sender.start();

    // 50 colour changes in rapid succession.
    for (int i = 0; i < 50; ++i) {
        sender.request(LightColour{static_cast<uint8_t>(i), 0, 0});
    }
    CHECK(waitLightIdle(sender, 5000ms));
    std::this_thread::sleep_for(200ms);

    auto records = light.colours();
    note("50 rapid changes: " + std::to_string(records.size()) +
         " sends, max overlapping: " + std::to_string(light.maxOverlapping()));
    CHECK_EQ(light.maxOverlapping(), 1);
    // The last colour to land is the newest (i=49).
    CHECK(records.back().colour == (LightColour{49, 0, 0}));
    sender.stop();
}

void testSlowLightNeverBlocksSendData() {
    FakeLight light;
    light.setReplyDelay(50ms);

    LightSender sender(light.sendFn(), LightSender::defaultTiming());
    sender.start();

    // Simulate 2,000 frames of rapid colour changes. If request() waited on
    // the light, this would take 2000 * 50 ms = 100 seconds.
    const auto start = Clock::now();
    for (int i = 0; i < 2000; ++i) {
        sender.request(LightColour{static_cast<uint8_t>(i & 0xFF),
                                   static_cast<uint8_t>((i >> 8) & 0xFF), 0});
    }
    const auto elapsed = Clock::now() - start;
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    note("2,000 requests in " + std::to_string(elapsedMs) + " ms");
    // All 2,000 requests should complete in well under a second.
    CHECK(elapsed < 500ms);
    CHECK(waitLightIdle(sender, 5000ms));
    sender.stop();
}

void testUnreachableLightNeverBlocksSendData() {
    FakeLight light;
    light.setFail(true);

    LightSender sender(light.sendFn(), LightSender::Timing{40ms, 160ms, 500ms});
    sender.start();

    const auto start = Clock::now();
    for (int i = 0; i < 100; ++i) {
        sender.request(LightColour{255, static_cast<uint8_t>(i), 0});
    }
    const auto elapsed = Clock::now() - start;
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    note("100 requests to unreachable light in " + std::to_string(elapsedMs) + " ms");
    CHECK(elapsed < 200ms);

    // Wait for the sender to give up.
    CHECK(waitUntil([&] { return sender.gaveUp(); }, 2000ms));
    CHECK_EQ(sender.stats().delivered, uint64_t{0});
    sender.stop();
}

void testLightShutdownJoinsCleanly() {
    // Sender with a slow light, stopped mid-send.
    {
        FakeLight light;
        light.setReplyDelay(200ms);

        LightSender sender(light.sendFn(), LightSender::defaultTiming());
        sender.start();
        sender.request(LightColour{255, 0, 0});
        std::this_thread::sleep_for(20ms);  // let the send start
        const auto start = Clock::now();
        sender.stop();  // should join promptly
        const long long stopMs = msSince(start);
        note("stop while light is slow: " + std::to_string(stopMs) + " ms");
        CHECK(stopMs < 250);
    }
    // Sender in a retry wait.
    {
        FakeLight light;
        light.setFail(true);

        LightSender sender(light.sendFn(),
                           LightSender::Timing{30000ms, 30000ms, std::chrono::minutes(2)});
        sender.start();
        sender.request(LightColour{0, 255, 0});
        CHECK(waitUntil([&] { return sender.stats().failed == 1; }, 1000ms));
        const auto start = Clock::now();
        sender.stop();
        const long long stopMs = msSince(start);
        note("stop during a 30 s retry wait: " + std::to_string(stopMs) + " ms");
        CHECK(stopMs < 250);
    }
}

void testLightRetryDeliversAfterRecovery() {
    FakeLight light;
    light.setFail(true);

    LightSender sender(light.sendFn(), LightSender::Timing{40ms, 160ms});
    sender.start();

    sender.request(LightColour{128, 64, 32});
    CHECK(waitUntil([&] { return sender.stats().failed >= 2; }, 1000ms));
    note("failed " + std::to_string(sender.stats().failed) + " times so far");

    // Light recovers.
    light.setFail(false);
    CHECK(waitLightIdle(sender, 1000ms));
    CHECK(light.lastColour() == (LightColour{128, 64, 32}));
    note("recovered: delivered " + std::to_string(sender.stats().delivered));
    CHECK_EQ(sender.stats().delivered, uint64_t{1});
    sender.stop();
}

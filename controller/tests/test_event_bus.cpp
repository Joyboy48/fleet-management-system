#include "infra/event_bus.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <thread>

using namespace std::chrono_literals;

TEST(EventBus, PublishAssignsIncreasingIds) {
    EventBus bus;
    EXPECT_EQ(bus.last_id(), 0u);
    EXPECT_EQ(bus.publish("a", "{}"), 1u);
    EXPECT_EQ(bus.publish("b", "{}"), 2u);
    EXPECT_EQ(bus.last_id(), 2u);
}

TEST(EventBus, WaitReturnsOnlyNewerEventsInOrder) {
    EventBus bus;
    bus.publish("a", "1");
    bus.publish("b", "2");
    bus.publish("c", "3");
    auto batch = bus.wait(1, 0ms);
    ASSERT_EQ(batch.events.size(), 2u);
    EXPECT_EQ(batch.events[0].type, "b");
    EXPECT_EQ(batch.events[1].data, "3");
    EXPECT_EQ(batch.last_id, 3u);
    EXPECT_FALSE(batch.gap);
    EXPECT_FALSE(batch.closed);
}

TEST(EventBus, WaitTimesOutWithAnEmptyBatch) {
    EventBus bus;
    bus.publish("a", "{}");
    auto start = std::chrono::steady_clock::now();
    auto batch = bus.wait(1, 30ms);
    EXPECT_GE(std::chrono::steady_clock::now() - start, 25ms);
    EXPECT_TRUE(batch.events.empty());
    EXPECT_FALSE(batch.gap);
    EXPECT_EQ(batch.last_id, 1u);
}

TEST(EventBus, WaiterWakesWhenAnotherThreadPublishes) {
    EventBus bus;
    std::atomic<bool> got{false};
    std::thread waiter([&] {
        auto batch = bus.wait(0, 5s);
        got = batch.events.size() == 1 && batch.events[0].type == "node";
    });
    std::this_thread::sleep_for(20ms);
    bus.publish("node", "{}");
    waiter.join();
    EXPECT_TRUE(got);
}

TEST(EventBus, ClientThatFellBehindTheBufferGetsAGap) {
    EventBus bus(3);
    for (int i = 0; i < 5; ++i) bus.publish("e", std::to_string(i + 1));   // keeps ids 3..5
    auto batch = bus.wait(1, 0ms);
    EXPECT_TRUE(batch.gap);
    ASSERT_EQ(batch.events.size(), 3u);
    EXPECT_EQ(batch.events.front().id, 3u);

    // Exactly at the edge of the buffer is not a gap.
    EXPECT_FALSE(bus.wait(2, 0ms).gap);
}

TEST(EventBus, ClientAheadOfUsAfterARestartGetsAGapAndEverything) {
    EventBus bus;
    bus.publish("a", "{}");
    bus.publish("b", "{}");
    auto batch = bus.wait(100, 5s);   // must not block: the id can't be ours
    EXPECT_TRUE(batch.gap);
    EXPECT_EQ(batch.events.size(), 2u);
    EXPECT_EQ(batch.last_id, 2u);
}

TEST(EventBus, CloseWakesWaitersAndLaterWaitsReturnAtOnce) {
    EventBus bus;
    std::atomic<bool> closed{false};
    std::thread waiter([&] { closed = bus.wait(0, 10s).closed; });
    std::this_thread::sleep_for(20ms);
    bus.close();
    waiter.join();
    EXPECT_TRUE(closed);
    EXPECT_TRUE(bus.wait(0, 10s).closed);
}

TEST(EventBus, CapsConcurrentSubscribers) {
    EventBus bus;
    EXPECT_TRUE(bus.try_subscribe(2));
    EXPECT_TRUE(bus.try_subscribe(2));
    EXPECT_FALSE(bus.try_subscribe(2));
    EXPECT_EQ(bus.subscribers(), 2u);
    bus.unsubscribe();
    EXPECT_TRUE(bus.try_subscribe(2));
    bus.close();
    bus.unsubscribe();
    EXPECT_FALSE(bus.try_subscribe(10));   // no new streams while shutting down
}

TEST(EventBus, FormatsServerSentEvents) {
    EXPECT_EQ(format_sse({7, "node", R"({"a":1})"}), "id: 7\nevent: node\ndata: {\"a\":1}\n\n");
    // id 0: not replayable, no id line (so it doesn't move Last-Event-ID).
    EXPECT_EQ(format_sse({0, "hello", "{}"}), "event: hello\ndata: {}\n\n");
    // A newline in data would end the field early; each line gets its own "data:".
    EXPECT_EQ(format_sse({1, "x", "a\nb"}), "id: 1\nevent: x\ndata: a\ndata: b\n\n");
}

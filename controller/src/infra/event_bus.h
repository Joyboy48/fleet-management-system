#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

// Fan-out of live events to the /events stream (Server-Sent Events).
//
// Every event gets an increasing id. The bus keeps the last `capacity`
// events, so a client that reconnects with Last-Event-ID receives what it
// missed. If it fell further behind than that, or the id is from before a
// controller restart, wait() reports a gap and the client re-fetches a
// snapshot instead of silently missing changes.
//
// Thread-safe. Publishing never blocks on slow subscribers: each stream
// pulls from the buffer at its own pace.
class EventBus {
public:
    struct Event {
        uint64_t    id = 0;     // 0 = not replayable (no "id:" line)
        std::string type;
        std::string data;       // JSON
    };
    struct Batch {
        std::vector<Event> events;    // oldest first
        uint64_t           last_id = 0;
        bool               gap     = false;   // events were missed: resync
        bool               closed  = false;   // shutting down: end the stream
    };

    explicit EventBus(size_t capacity = 512);

    EventBus(const EventBus&) = delete;
    EventBus& operator=(const EventBus&) = delete;

    // Returns the new event's id.
    uint64_t publish(const std::string& type, std::string data);

    // Events newer than `after`. Blocks until there is at least one, the
    // timeout passes (empty batch: send a keep-alive), or close().
    Batch wait(uint64_t after, std::chrono::milliseconds timeout);

    uint64_t last_id() const;

    // Wakes every waiter with `closed`; later waits return immediately.
    void close();

    // Caps concurrent streams: each one holds an HTTP worker thread.
    bool   try_subscribe(size_t max);
    void   unsubscribe();
    size_t subscribers() const;

private:
    const size_t            capacity_;
    mutable std::mutex      mutex_;
    std::condition_variable cv_;
    std::deque<Event>       buffer_;
    uint64_t                last_id_     = 0;
    size_t                  subscribers_ = 0;
    bool                    closed_      = false;
};

// One event in text/event-stream format. Multi-line data becomes several
// "data:" lines, as the format requires.
std::string format_sse(const EventBus::Event& e);

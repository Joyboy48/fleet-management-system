#include "infra/event_bus.h"

#include <algorithm>

EventBus::EventBus(size_t capacity) : capacity_(std::max<size_t>(1, capacity)) {}

uint64_t EventBus::publish(const std::string& type, std::string data) {
    uint64_t id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        id = ++last_id_;
        buffer_.push_back({id, type, std::move(data)});
        while (buffer_.size() > capacity_) buffer_.pop_front();
    }
    cv_.notify_all();
    return id;
}

EventBus::Batch EventBus::wait(uint64_t after, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex_);
    // after != last_id_ covers both "something new" and "client is ahead of
    // us" (its id is from before a restart).
    cv_.wait_for(lock, timeout, [&] { return closed_ || last_id_ != after; });

    Batch b;
    b.last_id = last_id_;
    if (closed_) {
        b.closed = true;
        return b;
    }
    if (last_id_ == after) return b;   // timed out

    if (after > last_id_) {
        b.gap = true;                  // restarted since the client's last event
        after = 0;
    } else if (buffer_.empty() || buffer_.front().id > after + 1) {
        b.gap = true;                  // fell behind the replay buffer
    }
    for (const auto& e : buffer_) {
        if (e.id > after) b.events.push_back(e);
    }
    return b;
}

uint64_t EventBus::last_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return last_id_;
}

void EventBus::close() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
    }
    cv_.notify_all();
}

bool EventBus::try_subscribe(size_t max) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (closed_ || subscribers_ >= max) return false;
    ++subscribers_;
    return true;
}

void EventBus::unsubscribe() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (subscribers_ > 0) --subscribers_;
}

size_t EventBus::subscribers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return subscribers_;
}

std::string format_sse(const EventBus::Event& e) {
    std::string out;
    if (e.id != 0) out += "id: " + std::to_string(e.id) + "\n";
    out += "event: " + e.type + "\n";
    size_t start = 0;
    while (true) {
        size_t nl = e.data.find('\n', start);
        out += "data: " + e.data.substr(start, nl == std::string::npos ? std::string::npos : nl - start) + "\n";
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
    out += "\n";
    return out;
}

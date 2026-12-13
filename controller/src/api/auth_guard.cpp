#include "api/auth_guard.h"

AuthGuard::AuthGuard(std::string api_key, int max_failures, std::chrono::seconds window, NowFn now)
    : api_key_(std::move(api_key)),
      max_failures_(max_failures),
      window_(window),
      now_(std::move(now)) {}

bool AuthGuard::constant_time_equals(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

std::string AuthGuard::actor_id() const {
    if (api_key_.empty()) return "anonymous (auth disabled)";
    return "api-key:..." + api_key_.substr(api_key_.size() >= 4 ? api_key_.size() - 4 : 0);
}

bool AuthGuard::locked_out_locked(const std::string& client, Clock::time_point now) {
    auto it = failures_.find(client);
    if (it == failures_.end()) return false;
    if (now - it->second.start > window_) {
        failures_.erase(it);
        return false;
    }
    return it->second.count >= max_failures_;
}

void AuthGuard::record_failure_locked(const std::string& client, Clock::time_point now) {
    // Keep memory bounded: sweep expired windows when the map gets large.
    if (failures_.size() > 10000) {
        for (auto it = failures_.begin(); it != failures_.end();) {
            it = (now - it->second.start > window_) ? failures_.erase(it) : std::next(it);
        }
    }
    auto& w = failures_[client];
    if (w.count == 0 || now - w.start > window_) {
        w.count = 0;
        w.start = now;
    }
    ++w.count;
}

AuthGuard::Decision AuthGuard::check(const std::string& presented_key, const std::string& client) {
    if (api_key_.empty()) return Decision::Allowed;

    std::lock_guard<std::mutex> lock(mutex_);
    auto now = now_();
    if (locked_out_locked(client, now)) return Decision::LockedOut;
    if (!constant_time_equals(presented_key, api_key_)) {
        record_failure_locked(client, now);
        return Decision::Unauthorized;
    }
    return Decision::Allowed;
}

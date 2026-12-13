#pragma once

#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>

// API key check with per-client brute-force lockout.
//
// After `max_failures` bad keys from one client within `window`, that client
// is locked out (even with the right key) until the window passes.
class AuthGuard {
public:
    using Clock = std::chrono::steady_clock;
    using NowFn = std::function<Clock::time_point()>;

    explicit AuthGuard(std::string api_key,
                       int max_failures = 10,
                       std::chrono::seconds window = std::chrono::seconds(60),
                       NowFn now = [] { return Clock::now(); });

    enum class Decision { Allowed, Unauthorized, LockedOut };
    Decision check(const std::string& presented_key, const std::string& client);

    // False only when running with FLEET_ALLOW_NO_AUTH (empty key).
    bool enabled() const { return !api_key_.empty(); }

    // Safe identifier for logs: never the key itself.
    std::string actor_id() const;

    // No early exit, so timing doesn't reveal how much of a guess was right.
    static bool constant_time_equals(const std::string& a, const std::string& b);

private:
    struct Window {
        int               count = 0;
        Clock::time_point start;
    };

    bool locked_out_locked(const std::string& client, Clock::time_point now);
    void record_failure_locked(const std::string& client, Clock::time_point now);

    std::string          api_key_;
    int                  max_failures_;
    std::chrono::seconds window_;
    NowFn                now_;

    std::mutex                              mutex_;
    std::unordered_map<std::string, Window> failures_;
};

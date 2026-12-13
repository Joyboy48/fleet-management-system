#include "api/auth_guard.h"

#include <gtest/gtest.h>

#include <thread>
#include <vector>

using namespace std::chrono_literals;
using Decision = AuthGuard::Decision;

namespace {
const std::string kKey = "0123456789abcdef0123456789abcdef";

// A clock the test controls.
struct FakeClock {
    AuthGuard::Clock::time_point t{};
    AuthGuard::NowFn fn() { return [this] { return t; }; }
};
} // namespace

TEST(AuthGuard, AllowsCorrectKey) {
    AuthGuard g(kKey);
    EXPECT_EQ(g.check(kKey, "1.1.1.1"), Decision::Allowed);
}

TEST(AuthGuard, RejectsWrongMissingAndPrefixKeys) {
    AuthGuard g(kKey);
    EXPECT_EQ(g.check("", "1.1.1.1"), Decision::Unauthorized);
    EXPECT_EQ(g.check("wrong", "1.1.1.1"), Decision::Unauthorized);
    EXPECT_EQ(g.check(kKey.substr(0, 31), "1.1.1.1"), Decision::Unauthorized);
    EXPECT_EQ(g.check(kKey + "x", "1.1.1.1"), Decision::Unauthorized);
}

TEST(AuthGuard, DisabledWhenKeyEmpty) {
    AuthGuard g("");
    EXPECT_FALSE(g.enabled());
    EXPECT_EQ(g.check("anything", "1.1.1.1"), Decision::Allowed);
}

TEST(AuthGuard, LocksOutAfterMaxFailuresEvenWithCorrectKey) {
    FakeClock clock;
    AuthGuard g(kKey, 3, 60s, clock.fn());
    for (int i = 0; i < 3; ++i) EXPECT_EQ(g.check("bad", "9.9.9.9"), Decision::Unauthorized);
    EXPECT_EQ(g.check(kKey, "9.9.9.9"), Decision::LockedOut);
}

TEST(AuthGuard, LockoutIsPerClient) {
    FakeClock clock;
    AuthGuard g(kKey, 2, 60s, clock.fn());
    g.check("bad", "attacker");
    g.check("bad", "attacker");
    EXPECT_EQ(g.check(kKey, "attacker"), Decision::LockedOut);
    EXPECT_EQ(g.check(kKey, "someone-else"), Decision::Allowed);
}

TEST(AuthGuard, LockoutExpiresAfterWindow) {
    FakeClock clock;
    AuthGuard g(kKey, 2, 60s, clock.fn());
    g.check("bad", "c");
    g.check("bad", "c");
    EXPECT_EQ(g.check(kKey, "c"), Decision::LockedOut);
    clock.t += 61s;
    EXPECT_EQ(g.check(kKey, "c"), Decision::Allowed);
}

TEST(AuthGuard, FailuresOutsideWindowDoNotAccumulate) {
    FakeClock clock;
    AuthGuard g(kKey, 3, 60s, clock.fn());
    g.check("bad", "c");
    g.check("bad", "c");
    clock.t += 61s;
    g.check("bad", "c");   // starts a new window with count 1
    EXPECT_EQ(g.check(kKey, "c"), Decision::Allowed);
}

TEST(AuthGuard, ActorIdNeverContainsTheKey) {
    AuthGuard g(kKey);
    std::string id = g.actor_id();
    EXPECT_EQ(id.find(kKey), std::string::npos);
    EXPECT_EQ(id, "api-key:...cdef");
}

TEST(AuthGuard, ConstantTimeEquals) {
    EXPECT_TRUE(AuthGuard::constant_time_equals("abc", "abc"));
    EXPECT_FALSE(AuthGuard::constant_time_equals("abc", "abd"));
    EXPECT_FALSE(AuthGuard::constant_time_equals("abc", "ab"));
    EXPECT_TRUE(AuthGuard::constant_time_equals("", ""));
}

TEST(AuthGuard, ConcurrentChecksAreSafe) {
    AuthGuard g(kKey, 1000000, 60s);
    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 500; ++i) {
                g.check(i % 2 ? kKey : "bad", "client" + std::to_string(t));
            }
        });
    }
    for (auto& th : threads) th.join();
    EXPECT_EQ(g.check(kKey, "client0"), Decision::Allowed);
}

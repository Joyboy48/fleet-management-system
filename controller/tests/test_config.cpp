#include "app/config.h"

#include <gtest/gtest.h>

#include <cstdlib>

namespace {
const char* const kVars[] = {
    "FLEET_API_KEY", "FLEET_ALLOW_NO_AUTH", "FLEET_BIND_ADDR", "FLEET_PORT", "FLEET_CORS_ORIGIN",
    "FLEET_SSH_KEY", "FLEET_SSH_KNOWN_HOSTS", "FLEET_SSH_HOST_KEY_POLICY",
    "FLEET_ALLOW_SSH_PASSWORD", "FLEET_SSH_TIMEOUT",
};
const char* const kGoodKey = "0123456789abcdef0123";

// Clears all FLEET_* variables before each test so they can't leak between tests.
struct ConfigTest : ::testing::Test {
    void SetUp() override {
        for (auto v : kVars) unsetenv(v);
    }
    void TearDown() override { SetUp(); }
};
} // namespace

TEST_F(ConfigTest, RequiresApiKey) {
    Config c;
    std::string err;
    EXPECT_FALSE(load_config_from_env(c, err));
    EXPECT_NE(err.find("FLEET_API_KEY"), std::string::npos);
}

TEST_F(ConfigTest, RejectsShortKey) {
    setenv("FLEET_API_KEY", "short", 1);
    Config c;
    std::string err;
    EXPECT_FALSE(load_config_from_env(c, err));
}

TEST_F(ConfigTest, SecureDefaults) {
    setenv("FLEET_API_KEY", kGoodKey, 1);
    Config c;
    std::string err;
    ASSERT_TRUE(load_config_from_env(c, err)) << err;
    EXPECT_EQ(c.bind_addr, "127.0.0.1");
    EXPECT_EQ(c.port, 8000);
    EXPECT_EQ(c.ssh_host_key_policy, "strict");
    EXPECT_FALSE(c.allow_ssh_password);
    EXPECT_FALSE(c.allow_no_auth);
    EXPECT_EQ(c.ssh_timeout_sec, 30);
}

TEST_F(ConfigTest, NoAuthOnlyWhenExplicit) {
    setenv("FLEET_ALLOW_NO_AUTH", "1", 1);
    Config c;
    std::string err;
    ASSERT_TRUE(load_config_from_env(c, err)) << err;
    EXPECT_TRUE(c.api_key.empty());
    EXPECT_TRUE(c.allow_no_auth);
}

TEST_F(ConfigTest, ParsesOverrides) {
    setenv("FLEET_API_KEY", kGoodKey, 1);
    setenv("FLEET_BIND_ADDR", "0.0.0.0", 1);
    setenv("FLEET_PORT", "9000", 1);
    setenv("FLEET_SSH_HOST_KEY_POLICY", "accept-new", 1);
    setenv("FLEET_ALLOW_SSH_PASSWORD", "true", 1);
    setenv("FLEET_SSH_TIMEOUT", "5", 1);
    Config c;
    std::string err;
    ASSERT_TRUE(load_config_from_env(c, err)) << err;
    EXPECT_EQ(c.bind_addr, "0.0.0.0");
    EXPECT_EQ(c.port, 9000);
    EXPECT_EQ(c.ssh_host_key_policy, "accept-new");
    EXPECT_TRUE(c.allow_ssh_password);
    EXPECT_EQ(c.ssh_timeout_sec, 5);
}

TEST_F(ConfigTest, RejectsBadValues) {
    setenv("FLEET_API_KEY", kGoodKey, 1);
    const std::pair<const char*, const char*> bad[] = {
        {"FLEET_PORT", "0"},
        {"FLEET_PORT", "70000"},
        {"FLEET_PORT", "80abc"},
        {"FLEET_SSH_HOST_KEY_POLICY", "yolo"},
        {"FLEET_SSH_TIMEOUT", "0"},
        {"FLEET_SSH_TIMEOUT", "-5"},
    };
    for (const auto& [var, value] : bad) {
        setenv(var, value, 1);
        Config c;
        std::string err;
        EXPECT_FALSE(load_config_from_env(c, err)) << var << "=" << value;
        unsetenv(var);
    }
}

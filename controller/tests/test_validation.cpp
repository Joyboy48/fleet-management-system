#include "core/validation.h"

#include <gtest/gtest.h>

TEST(Validation, NodeNameAcceptsSafeNames) {
    EXPECT_TRUE(is_valid_node_name("node1"));
    EXPECT_TRUE(is_valid_node_name("web-01_eu"));
    EXPECT_TRUE(is_valid_node_name(std::string(64, 'a')));
}

TEST(Validation, NodeNameRejectsInjectionAndBadLengths) {
    EXPECT_FALSE(is_valid_node_name(""));
    EXPECT_FALSE(is_valid_node_name(std::string(65, 'a')));
    EXPECT_FALSE(is_valid_node_name("node1; rm -rf /"));
    EXPECT_FALSE(is_valid_node_name("$(whoami)"));
    EXPECT_FALSE(is_valid_node_name("a b"));
    EXPECT_FALSE(is_valid_node_name("../etc"));
}

TEST(Validation, HostAcceptsHostnamesAndIps) {
    EXPECT_TRUE(is_valid_host("localhost"));
    EXPECT_TRUE(is_valid_host("10.0.0.12"));
    EXPECT_TRUE(is_valid_host("db-1.internal.example.com"));
    EXPECT_TRUE(is_valid_host("::1"));
    EXPECT_TRUE(is_valid_host("fe80::1ff:fe23:4567:890a"));
}

TEST(Validation, HostRejectsShellAndOptionInjection) {
    EXPECT_FALSE(is_valid_host(""));
    EXPECT_FALSE(is_valid_host("1.2.3.4; rm -rf /"));
    EXPECT_FALSE(is_valid_host("host`id`"));
    EXPECT_FALSE(is_valid_host("-oProxyCommand=evil"));  // would look like an ssh option
    EXPECT_FALSE(is_valid_host(std::string(254, 'a')));
}

TEST(Validation, SshUser) {
    EXPECT_TRUE(is_valid_ssh_user("root"));
    EXPECT_TRUE(is_valid_ssh_user("_svc"));
    EXPECT_TRUE(is_valid_ssh_user("deploy.bot-2"));
    EXPECT_FALSE(is_valid_ssh_user(""));
    EXPECT_FALSE(is_valid_ssh_user("1root"));
    EXPECT_FALSE(is_valid_ssh_user("ops;id"));
    EXPECT_FALSE(is_valid_ssh_user(std::string(33, 'a')));
}

TEST(Validation, Port) {
    EXPECT_TRUE(is_valid_port(1));
    EXPECT_TRUE(is_valid_port(65535));
    EXPECT_FALSE(is_valid_port(0));
    EXPECT_FALSE(is_valid_port(-1));
    EXPECT_FALSE(is_valid_port(65536));
}

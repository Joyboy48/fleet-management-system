#include "core/node_registry.h"
#include "infra/node_store.h"

#include <gtest/gtest.h>

#include <thread>
#include <vector>

namespace {
struct RegistryFixture : ::testing::Test {
    NodeStore store;
    std::unique_ptr<NodeRegistry> reg;
    void SetUp() override {
        std::string err;
        ASSERT_TRUE(store.open(":memory:", err)) << err;
        reg = std::make_unique<NodeRegistry>(store);
    }
};
} // namespace

using AddStatus    = NodeRegistry::AddStatus;
using RemoveStatus = NodeRegistry::RemoveStatus;

TEST_F(RegistryFixture, AddFindAndPersist) {
    auto r = reg->add("n1", "10.0.0.1", 9100);
    ASSERT_EQ(r.status, AddStatus::Added);
    EXPECT_EQ(r.node.status, NodeStatus::Unknown);

    ASSERT_TRUE(reg->find("n1").has_value());
    ASSERT_TRUE(reg->find_by_ip("10.0.0.1").has_value());
    EXPECT_FALSE(reg->find("nope").has_value());
    EXPECT_EQ(store.load_all().size(), 1u);   // written through
}

TEST_F(RegistryFixture, DuplicateNameRejected) {
    reg->add("n1", "10.0.0.1", 9100);
    EXPECT_EQ(reg->add("n1", "10.0.0.2", 9100).status, AddStatus::DuplicateName);
}

TEST_F(RegistryFixture, SamePortOnDifferentHostsIsAllowed) {
    // Regression: the old code bumped the port for any node using it,
    // even on a different host, which pointed Prometheus at the wrong port.
    reg->add("a", "10.0.0.1", 9100);
    auto r = reg->add("b", "10.0.0.2", 9100);
    ASSERT_EQ(r.status, AddStatus::Added);
    EXPECT_EQ(r.node.port, 9100);
}

TEST_F(RegistryFixture, SameEndpointGetsNextFreePort) {
    reg->add("a", "localhost", 9101);
    reg->add("b", "localhost", 9102);
    auto r = reg->add("c", "localhost", 9101);
    ASSERT_EQ(r.status, AddStatus::Added);
    EXPECT_EQ(r.node.port, 9103);
}

TEST_F(RegistryFixture, NoFreePortAtTopOfRange) {
    reg->add("a", "h", 65535);
    EXPECT_EQ(reg->add("b", "h", 65535).status, AddStatus::NoFreePort);
}

TEST_F(RegistryFixture, Remove) {
    reg->add("n1", "10.0.0.1", 9100);
    auto r = reg->remove("n1");
    EXPECT_EQ(r.status, RemoveStatus::Removed);
    EXPECT_EQ(r.node.ip, "10.0.0.1");
    EXPECT_EQ(reg->remove("n1").status, RemoveStatus::NotFound);
    EXPECT_TRUE(store.load_all().empty());
}

TEST_F(RegistryFixture, StoreFailureLeavesMemoryUnchanged) {
    reg->add("n1", "10.0.0.1", 9100);
    store.close();   // every store write now fails
    EXPECT_EQ(reg->add("n2", "10.0.0.2", 9100).status, AddStatus::StoreError);
    EXPECT_EQ(reg->remove("n1").status, RemoveStatus::StoreError);
    EXPECT_EQ(reg->snapshot().size(), 1u);
    EXPECT_TRUE(reg->find("n1").has_value());
}

TEST_F(RegistryFixture, LoadFromStore) {
    store.insert({"x", "1.1.1.1", 9100});
    store.insert({"y", "1.1.1.2", 9100});
    EXPECT_EQ(reg->load_from_store(), 2u);
    EXPECT_TRUE(reg->find("y").has_value());
}

TEST_F(RegistryFixture, ApplyHealthReportsOnlyTransitions) {
    reg->add("a", "h1", 9100);
    reg->add("b", "h2", 9100);

    auto t1 = reg->apply_health({{"h1:9100", true}, {"h2:9100", false}});
    ASSERT_EQ(t1.size(), 2u);   // UNKNOWN -> UP, UNKNOWN -> DOWN

    auto t2 = reg->apply_health({{"h1:9100", true}, {"h2:9100", false}});
    EXPECT_TRUE(t2.empty());    // nothing changed

    auto t3 = reg->apply_health({{"h1:9100", false}});
    ASSERT_EQ(t3.size(), 1u);
    EXPECT_EQ(t3[0].name, "a");
    EXPECT_EQ(t3[0].from, NodeStatus::Up);
    EXPECT_EQ(t3[0].to, NodeStatus::Down);

    auto c = reg->counts();
    EXPECT_EQ(c.total, 2);
    EXPECT_EQ(c.up, 0);
}

TEST_F(RegistryFixture, ConcurrentAddsAndReads) {
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 50; ++i) {
                reg->add("n" + std::to_string(t) + "_" + std::to_string(i), "h" + std::to_string(t), 9100 + i);
                reg->snapshot();
                reg->counts();
            }
        });
    }
    threads.emplace_back([&] {
        for (int i = 0; i < 100; ++i) reg->apply_health({{"h0:9100", i % 2 == 0}});
    });
    for (auto& th : threads) th.join();
    EXPECT_EQ(reg->counts().total, 200);
    EXPECT_EQ(store.load_all().size(), 200u);
}

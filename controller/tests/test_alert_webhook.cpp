#include "api/alert_webhook.h"

#include <gtest/gtest.h>

using json = nlohmann::json;

TEST(AlertWebhook, ParsesAlertmanagerPayload) {
    auto notices = parse_alertmanager_payload(json::parse(R"({
      "version": "4", "status": "firing", "receiver": "fleet-controller",
      "alerts": [
        {"status": "firing",
         "labels": {"alertname": "NodeDown", "instance": "localhost:9101", "severity": "critical"},
         "annotations": {"summary": "Node Exporter DOWN: localhost:9101"}},
        {"status": "resolved",
         "labels": {"alertname": "DiskAlmostFull", "node": "db-1"}}
      ]})"));
    ASSERT_EQ(notices.size(), 2u);
    EXPECT_EQ(notices[0].alertname, "NodeDown");
    EXPECT_TRUE(notices[0].firing);
    EXPECT_EQ(notices[0].instance, "localhost:9101");
    EXPECT_EQ(notices[0].summary, "Node Exporter DOWN: localhost:9101");
    EXPECT_FALSE(notices[1].firing);
    EXPECT_EQ(notices[1].node, "db-1");
}

TEST(AlertWebhook, SkipsMalformedAlerts) {
    auto notices = parse_alertmanager_payload(json::parse(R"({"alerts": [
        "not an object",
        {"status": "firing", "labels": {"instance": "x:1"}},
        {"status": "firing", "labels": {"alertname": 42}},
        {"labels": {"alertname": "Ok"}}
    ]})"));
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].alertname, "Ok");
    EXPECT_TRUE(notices[0].firing);   // missing status defaults to firing
}

TEST(AlertWebhook, RejectsPayloadWithoutAlerts) {
    EXPECT_THROW(parse_alertmanager_payload(json::parse(R"({"status": "firing"})")), std::invalid_argument);
    EXPECT_THROW(parse_alertmanager_payload(json::parse("[]")), std::invalid_argument);
}

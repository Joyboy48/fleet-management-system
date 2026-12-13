#include "core/runbook.h"
#include "infra/runbook_loader.h"

#include <gtest/gtest.h>

namespace {
const Node kNode{"web-1", "10.0.0.7", 9100, NodeStatus::Down};

std::string load_error(const std::string& json_text) {
    RunbookSet set;
    std::string err;
    EXPECT_FALSE(load_runbooks_from_json(json_text, set, err)) << json_text;
    return err;
}
} // namespace

TEST(RunbookTemplate, RendersKnownPlaceholders) {
    EXPECT_EQ(render_template("docker start {{node}}", kNode), "docker start web-1");
    EXPECT_EQ(render_template("{{ip}}:{{port}}", kNode), "10.0.0.7:9100");
    EXPECT_EQ(render_template("no placeholders", kNode), "no placeholders");
    EXPECT_EQ(render_template("{{node}}{{node}}", kNode), "web-1web-1");
}

TEST(RunbookTemplate, DetectsUnknownPlaceholders) {
    EXPECT_EQ(find_unknown_placeholder("restart {{node}} on {{ip}}"), "");
    EXPECT_EQ(find_unknown_placeholder("rm -rf {{path}}"), "{{path}}");
    EXPECT_EQ(find_unknown_placeholder("broken {{node"), "{{node");
}

TEST(RunbookTemplate, DescribeAction) {
    Runbook local;
    local.executor = ExecutorKind::Local;
    local.argv = {"docker", "start", "{{node}}"};
    EXPECT_EQ(describe_action(local, kNode), "local: docker start web-1");

    Runbook ssh;
    ssh.executor = ExecutorKind::Ssh;
    ssh.ssh_user = "fleet";
    ssh.command  = "df -h";
    EXPECT_EQ(describe_action(ssh, kNode), "ssh fleet@10.0.0.7: df -h");
}

TEST(RunbookLoader, LoadsValidFileWithDefaults) {
    RunbookSet set;
    std::string err;
    ASSERT_TRUE(load_runbooks_from_json(R"({
      "global_max_per_hour": 7,
      "defaults": {"mode": "dry-run", "cooldown_seconds": 30},
      "runbooks": [
        {"name": "restart", "alert": "NodeDown", "mode": "auto", "executor": "local",
         "argv": ["docker", "start", "{{node}}"], "timeout_seconds": 10},
        {"name": "disk", "alert": "DiskAlmostFull", "executor": "ssh",
         "ssh_user": "fleet", "command": "df -h", "ssh_port": 2222}
      ]})", set, err)) << err;

    EXPECT_EQ(set.global_max_per_hour, 7);
    ASSERT_EQ(set.runbooks.size(), 2u);
    const Runbook* r = set.for_alert("NodeDown");
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(r->mode, RemediationMode::Auto);
    EXPECT_EQ(r->timeout_sec, 10);
    EXPECT_EQ(r->cooldown_sec, 30);   // from defaults

    const Runbook* d = set.for_alert("DiskAlmostFull");
    ASSERT_NE(d, nullptr);
    EXPECT_EQ(d->mode, RemediationMode::DryRun);   // from defaults
    EXPECT_EQ(d->ssh_port, 2222);
    EXPECT_EQ(set.for_alert("Nope"), nullptr);
}

TEST(RunbookLoader, ShippedRunbooksFileIsValid) {
    RunbookSet set;
    std::string err;
    ASSERT_TRUE(load_runbooks_from_file(FLEET_SOURCE_DIR "/config/runbooks.json", set, err)) << err;
    EXPECT_NE(set.for_alert("NodeDown"), nullptr);
}

TEST(RunbookLoader, RejectsInvalidRunbooks) {
    EXPECT_NE(load_error("not json").find("invalid JSON"), std::string::npos);
    EXPECT_NE(load_error(R"({"nope": []})").find("runbooks"), std::string::npos);

    auto one = [](const std::string& rb) { return R"({"runbooks": [)" + rb + "]}"; };
    EXPECT_NE(load_error(one(R"({"name":"x y","alert":"A","executor":"local","argv":["true"]})")).find("name"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","executor":"local","argv":["true"]})")).find("alert"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","mode":"yolo","executor":"local","argv":["true"]})")).find("mode"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"shell","command":"true"})")).find("executor"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"local","argv":[]})")).find("argv"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"local","argv":["rm","{{path}}"]})")).find("{{path}}"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"ssh","command":"df"})")).find("ssh_user"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"ssh","ssh_user":"u"})")).find("command"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"local","argv":["true"],"timeout_seconds":0})")).find("timeout"), std::string::npos);
    EXPECT_NE(load_error(one(R"({"name":"x","alert":"A","executor":"local","argv":["true"],"max_attempts_per_hour":"3"})")).find("max_attempts"), std::string::npos);
}

TEST(RunbookLoader, RejectsDuplicates) {
    EXPECT_NE(load_error(R"({"runbooks": [
        {"name":"a","alert":"A","executor":"local","argv":["true"]},
        {"name":"a","alert":"B","executor":"local","argv":["true"]}]})").find("duplicate"), std::string::npos);
    EXPECT_NE(load_error(R"({"runbooks": [
        {"name":"a","alert":"A","executor":"local","argv":["true"]},
        {"name":"b","alert":"A","executor":"local","argv":["true"]}]})").find("more than one"), std::string::npos);
}

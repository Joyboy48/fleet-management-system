#include "infra/action_executor.h"
#include "test_util.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>

using namespace std::chrono_literals;

TEST(LocalExecutor, CapturesOutputAndExitCode) {
    auto r = run_local_command({"sh", "-c", "echo out; echo err >&2; exit 3"}, 5);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.exit_status, 3);
    EXPECT_NE(r.output.find("out"), std::string::npos);
    EXPECT_NE(r.output.find("err"), std::string::npos);
}

TEST(LocalExecutor, SuccessIsExitZero) {
    auto r = run_local_command({"true"}, 5);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.exit_status, 0);
}

TEST(LocalExecutor, ArgumentsAreNotInterpretedByAShell) {
    // If a shell were involved, `; touch` would create the file.
    TempDir dir;
    std::string marker = dir.file("pwned");
    auto r = run_local_command({"echo", "node1; touch " + marker}, 5);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.output, "node1; touch " + marker + "\n");
    EXPECT_FALSE(std::filesystem::exists(marker));
}

TEST(LocalExecutor, MissingProgramIsReported) {
    auto r = run_local_command({"definitely-not-a-real-binary-xyz"}, 5);
    EXPECT_FALSE(r.ok);
    EXPECT_EQ(r.exit_status, 127);
    EXPECT_NE(r.error.find("could not execute"), std::string::npos);
}

TEST(LocalExecutor, TimeoutKillsTheWholeProcessGroup) {
    auto start = std::chrono::steady_clock::now();
    // The child spawns a grandchild; both must die on timeout.
    auto r = run_local_command({"sh", "-c", "sleep 30 & sleep 30"}, 1);
    auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_TRUE(r.timed_out);
    EXPECT_FALSE(r.ok);
    EXPECT_LT(elapsed, 5s);
}

TEST(LocalExecutor, ChildThatClosesOutputButKeepsRunningStillTimesOut) {
    // Regression: EOF on the pipe used to lead to an unbounded waitpid(),
    // hanging the single remediation worker.
    auto start = std::chrono::steady_clock::now();
    auto r = run_local_command({"sh", "-c", "exec >/dev/null 2>&1; sleep 30"}, 1);
    auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_TRUE(r.timed_out);
    EXPECT_FALSE(r.ok);
    EXPECT_LT(elapsed, 5s);
}

TEST(LocalExecutor, OutputIsCapped) {
    auto r = run_local_command({"sh", "-c", "head -c 100000 /dev/zero | tr '\\0' x"}, 5, 1000);
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.output.size(), 1000u);
}

TEST(LocalExecutor, ChildCanBeTerminatedNormally) {
    // The controller blocks SIGTERM; the child must not inherit that mask.
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &block, nullptr);
    auto r = run_local_command({"sh", "-c", "kill -TERM $$; sleep 5"}, 5);
    pthread_sigmask(SIG_UNBLOCK, &block, nullptr);
    EXPECT_EQ(r.exit_status, 128 + SIGTERM);
}

TEST(ActionExecutor, RendersTemplatesForLocalRunbooks) {
    Config cfg;
    ActionExecutor ex(cfg);
    Runbook rb;
    rb.executor = ExecutorKind::Local;
    rb.argv = {"echo", "{{node}}", "{{ip}}:{{port}}"};
    auto r = ex.run(rb, Node{"web-1", "10.0.0.7", 9100, NodeStatus::Down});
    EXPECT_TRUE(r.ok);
    EXPECT_EQ(r.output, "web-1 10.0.0.7:9100\n");
}

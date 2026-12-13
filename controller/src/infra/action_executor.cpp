#include "infra/action_executor.h"

#include "infra/ssh_executor.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

ActionResult run_local_command(const std::vector<std::string>& argv, int timeout_sec, size_t max_output) {
    ActionResult result;
    if (argv.empty()) {
        result.error = "empty argv";
        return result;
    }

    // Build the C argv before fork(): after fork in a multithreaded process
    // the child may only call async-signal-safe functions.
    std::vector<char*> cargv;
    for (const auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
    cargv.push_back(nullptr);

    int pipefd[2];
    if (pipe2(pipefd, O_CLOEXEC) != 0) {
        result.error = std::string("pipe failed: ") + std::strerror(errno);
        return result;
    }

    pid_t pid = fork();
    if (pid < 0) {
        result.error = std::string("fork failed: ") + std::strerror(errno);
        close(pipefd[0]);
        close(pipefd[1]);
        return result;
    }

    if (pid == 0) {
        // Child: own process group (so a timeout kills everything it spawned),
        // default signal handling (the controller blocks SIGTERM and ignores
        // SIGPIPE; both would otherwise be inherited across exec).
        setpgid(0, 0);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, nullptr);
        struct sigaction dfl{};
        dfl.sa_handler = SIG_DFL;
        sigaction(SIGPIPE, &dfl, nullptr);

        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, STDIN_FILENO);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        execvp(cargv[0], cargv.data());
        static const char msg[] = "exec failed\n";
        ssize_t ignored = write(STDERR_FILENO, msg, sizeof(msg) - 1);
        (void)ignored;
        _exit(127);
    }

    close(pipefd[1]);
    setpgid(pid, pid);   // also from the parent, to win the race with exec

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_sec);
    char buf[4096];
    bool eof = false;
    while (!eof) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                        deadline - std::chrono::steady_clock::now()).count();
        if (left <= 0) {
            result.timed_out = true;
            break;
        }
        struct pollfd pfd{pipefd[0], POLLIN, 0};
        int rc = poll(&pfd, 1, static_cast<int>(std::min<long long>(left, 200)));
        if (rc < 0 && errno != EINTR) break;
        if (rc <= 0) continue;
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            size_t room = result.output.size() < max_output ? max_output - result.output.size() : 0;
            result.output.append(buf, std::min(room, static_cast<size_t>(n)));
        } else if (n == 0 || errno != EINTR) {
            eof = true;
        }
    }
    close(pipefd[0]);

    // EOF on the pipe doesn't mean the child exited: it may have closed or
    // redirected its output and kept running. Keep the same deadline while
    // waiting for it, so one stuck action can't block the worker forever.
    int status = 0;
    bool reaped = false;
    while (!result.timed_out) {
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            reaped = true;
            break;
        }
        if (w < 0 && errno != EINTR) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            result.timed_out = true;
            break;
        }
        usleep(20 * 1000);
    }
    if (result.timed_out) kill(-pid, SIGKILL);   // the whole group, incl. grandchildren
    if (!reaped) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    }

    if (WIFEXITED(status)) {
        result.exit_status = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_status = 128 + WTERMSIG(status);
    }

    if (result.timed_out) {
        result.error = "timed out after " + std::to_string(timeout_sec) + "s";
    } else if (result.exit_status == 127 && result.output.find("exec failed") != std::string::npos) {
        result.error = "could not execute '" + argv[0] + "' (not found or not executable)";
    }
    result.ok = !result.timed_out && result.exit_status == 0;
    return result;
}

ActionResult ActionExecutor::run(const Runbook& rb, const Node& node) const {
    if (rb.executor == ExecutorKind::Local) {
        std::vector<std::string> argv;
        for (const auto& a : rb.argv) argv.push_back(render_template(a, node));
        return run_local_command(argv, rb.timeout_sec);
    }

    SshRequest req;
    req.host                 = node.ip;
    req.user                 = rb.ssh_user;
    req.port                 = rb.ssh_port;
    req.command              = render_template(rb.command, node);
    req.private_key_path     = cfg_.ssh_key_path;
    req.known_hosts_path     = cfg_.ssh_known_hosts;
    req.accept_new_host_keys = (cfg_.ssh_host_key_policy == "accept-new");
    req.allow_password       = false;   // runbooks never use passwords
    req.timeout_sec          = rb.timeout_sec;

    SshResult r = run_ssh_command(req);
    ActionResult out;
    out.ok          = r.ok && r.exit_status == 0;
    out.exit_status = r.exit_status;
    out.timed_out   = r.timed_out;
    out.output      = ssh_result_to_text(r);
    out.error       = r.error;
    return out;
}

#include "infra/ssh_executor.h"
#include <libssh/libssh.h>
#include <algorithm>
#include <chrono>
#include <type_traits>
#include <iostream>
#include <memory>
#include <string>

namespace {

constexpr size_t kMaxCapture = 1024 * 1024; // 1 MiB per stream

struct SessionDeleter {
    void operator()(ssh_session s) const {
        if (!s) return;
        if (ssh_is_connected(s)) ssh_disconnect(s);
        ssh_free(s);
    }
};
using SessionPtr = std::unique_ptr<std::remove_pointer_t<ssh_session>, SessionDeleter>;

struct ChannelDeleter {
    void operator()(ssh_channel c) const {
        if (!c) return;
        if (ssh_channel_is_open(c)) ssh_channel_close(c);
        ssh_channel_free(c);
    }
};
using ChannelPtr = std::unique_ptr<std::remove_pointer_t<ssh_channel>, ChannelDeleter>;

void append_capped(std::string& dst, const char* buf, int n, bool& truncated) {
    if (n <= 0) return;
    size_t room = dst.size() < kMaxCapture ? kMaxCapture - dst.size() : 0;
    size_t take = std::min(room, static_cast<size_t>(n));
    dst.append(buf, take);
    if (take < static_cast<size_t>(n)) truncated = true;
}

// Returns an empty string on success, or the reason the host is not trusted.
std::string verify_host_key(ssh_session session, bool accept_new) {
    switch (ssh_session_is_known_server(session)) {
        case SSH_KNOWN_HOSTS_OK:
            return "";
        case SSH_KNOWN_HOSTS_CHANGED:
            return "host key CHANGED for this server: possible man-in-the-middle attack. "
                   "Refusing to connect. If the change is legitimate, remove the old "
                   "entry from known_hosts.";
        case SSH_KNOWN_HOSTS_OTHER:
            return "server presented a different key type than the one in known_hosts. "
                   "Refusing to connect (possible attack).";
        case SSH_KNOWN_HOSTS_UNKNOWN:
        case SSH_KNOWN_HOSTS_NOT_FOUND:
            if (!accept_new) {
                return "host key is not in known_hosts and policy is 'strict'. Add it with "
                       "ssh-keyscan, or set FLEET_SSH_HOST_KEY_POLICY=accept-new.";
            }
            if (ssh_session_update_known_hosts(session) != SSH_OK) {
                return std::string("failed to record new host key: ") + ssh_get_error(session);
            }
            std::cout << "[SSH] New host key accepted and recorded (accept-new policy)\n";
            return "";
        case SSH_KNOWN_HOSTS_ERROR:
        default:
            return std::string("host key verification error: ") + ssh_get_error(session);
    }
}

bool authenticate(ssh_session session, const SshRequest& req) {
    // 1. SSH agent + default keys (~/.ssh/id_*)
    if (ssh_userauth_publickey_auto(session, nullptr, nullptr) == SSH_AUTH_SUCCESS) {
        return true;
    }
    // 2. Explicit key configured on the controller
    if (!req.private_key_path.empty()) {
        ssh_key key = nullptr;
        if (ssh_pki_import_privkey_file(req.private_key_path.c_str(), nullptr,
                                        nullptr, nullptr, &key) == SSH_OK) {
            int rc = ssh_userauth_publickey(session, nullptr, key);
            ssh_key_free(key);
            if (rc == SSH_AUTH_SUCCESS) return true;
        } else {
            std::cerr << "[SSH] Failed to load private key: " << req.private_key_path << "\n";
        }
    }
    // 3. Password, only when the operator explicitly enabled it
    if (req.allow_password && !req.password.empty()) {
        if (ssh_userauth_password(session, nullptr, req.password.c_str()) == SSH_AUTH_SUCCESS) {
            return true;
        }
    }
    return false;
}

} // namespace

SshResult run_ssh_command(const SshRequest& req) {
    SshResult result;

    SessionPtr session(ssh_new());
    if (!session) {
        result.error = "failed to create SSH session";
        return result;
    }

    int port = req.port;
    long timeout = req.timeout_sec;
    int verbosity = SSH_LOG_NOLOG;
    ssh_options_set(session.get(), SSH_OPTIONS_HOST, req.host.c_str());
    ssh_options_set(session.get(), SSH_OPTIONS_USER, req.user.c_str());
    ssh_options_set(session.get(), SSH_OPTIONS_PORT, &port);
    ssh_options_set(session.get(), SSH_OPTIONS_TIMEOUT, &timeout);
    ssh_options_set(session.get(), SSH_OPTIONS_LOG_VERBOSITY, &verbosity);
    if (!req.known_hosts_path.empty()) {
        ssh_options_set(session.get(), SSH_OPTIONS_KNOWNHOSTS, req.known_hosts_path.c_str());
    }

    if (ssh_connect(session.get()) != SSH_OK) {
        result.error = std::string("SSH connection failed: ") + ssh_get_error(session.get());
        return result;
    }

    std::string host_err = verify_host_key(session.get(), req.accept_new_host_keys);
    if (!host_err.empty()) {
        result.error = host_err;
        return result;
    }

    if (!authenticate(session.get(), req)) {
        result.error = req.allow_password
            ? "authentication failed (tried SSH keys and password)"
            : "authentication failed (SSH keys only; password auth is disabled)";
        return result;
    }

    ChannelPtr channel(ssh_channel_new(session.get()));
    if (!channel) {
        result.error = "failed to create SSH channel";
        return result;
    }
    if (ssh_channel_open_session(channel.get()) != SSH_OK) {
        result.error = std::string("failed to open channel: ") + ssh_get_error(session.get());
        return result;
    }
    if (ssh_channel_request_exec(channel.get(), req.command.c_str()) != SSH_OK) {
        result.error = std::string("failed to execute command: ") + ssh_get_error(session.get());
        return result;
    }

    // Drain stdout and stderr together so a chatty stderr can't fill the
    // channel window and deadlock the remote process.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(req.timeout_sec);
    char buf[4096];
    while (true) {
        if (std::chrono::steady_clock::now() > deadline) {
            result.timed_out = true;
            break;
        }
        int n = ssh_channel_read_timeout(channel.get(), buf, sizeof(buf), 0, 200);
#ifdef SSH_EOF
        if (n == SSH_EOF) n = 0;
#endif
        if (n == SSH_ERROR) {
            result.error = std::string("read error: ") + ssh_get_error(session.get());
            return result;
        }
        append_capped(result.stdout_data, buf, n, result.truncated);

        int m = ssh_channel_read_nonblocking(channel.get(), buf, sizeof(buf), 1);
#ifdef SSH_EOF
        if (m == SSH_EOF) m = 0;   // newer libssh signals EOF explicitly
#endif
        if (m == SSH_ERROR) {
            result.error = std::string("read error: ") + ssh_get_error(session.get());
            return result;
        }
        append_capped(result.stderr_data, buf, m, result.truncated);

        if (n <= 0 && m <= 0 && ssh_channel_is_eof(channel.get())) break;
    }

    if (result.timed_out) {
        result.error = "command timed out after " + std::to_string(req.timeout_sec) + "s";
        return result;
    }

    ssh_channel_send_eof(channel.get());
    ssh_channel_close(channel.get());
    result.exit_status = ssh_channel_get_exit_status(channel.get());
    result.ok = true;
    return result;
}

std::string ssh_result_to_text(const SshResult& r) {
    if (!r.ok) return "ERROR: " + r.error;
    std::string out = r.stdout_data;
    if (!r.stderr_data.empty()) out += "\n[STDERR]\n" + r.stderr_data;
    if (r.truncated) out += "\n[output truncated]";
    return out;
}

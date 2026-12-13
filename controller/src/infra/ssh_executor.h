#ifndef SSH_EXECUTOR_H
#define SSH_EXECUTOR_H

#include <string>

struct SshRequest {
    std::string host;
    std::string user;
    std::string command;
    int         port = 22;
    std::string password;            // used only if allow_password is true

    // Controller-side settings (from Config). Never taken from API requests.
    std::string private_key_path;    // explicit key; agent / ~/.ssh/id_* are tried first
    std::string known_hosts_path;    // empty = libssh default (~/.ssh/known_hosts)
    bool        accept_new_host_keys = false; // trust-on-first-use instead of strict
    bool        allow_password = false;
    int         timeout_sec = 30;
};

struct SshResult {
    bool        ok = false;          // connected, authenticated and ran the command
    int         exit_status = -1;    // remote exit code (-1 if unknown)
    bool        timed_out = false;
    bool        truncated = false;   // output exceeded the capture limit
    std::string stdout_data;
    std::string stderr_data;
    std::string error;               // set when ok == false
};

// Runs one command over SSH.
//
// Host key verification: the server's key must already be in known_hosts,
// unless accept_new_host_keys is set (then unknown keys are added on first
// connect). A CHANGED key is always rejected (possible MITM).
//
// Auth order: SSH agent / default keys -> private_key_path -> password
// (password only when allow_password is true).
SshResult run_ssh_command(const SshRequest& req);

// Human-readable form: stdout, then stderr, or the error message.
std::string ssh_result_to_text(const SshResult& r);

#endif

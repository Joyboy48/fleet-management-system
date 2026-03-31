#include "ssh_executor.h"
#include <libssh/libssh.h>
#include <iostream>
#include <string>

// ---------------------------------------------------------------------------
// Internal helper: run the command on an already-authenticated session
// ---------------------------------------------------------------------------
static std::string exec_on_session(ssh_session session, const std::string& command) {
    ssh_channel channel = ssh_channel_new(session);
    if (!channel) return "ERROR: Failed to create SSH channel";

    if (ssh_channel_open_session(channel) != SSH_OK) {
        ssh_channel_free(channel);
        return "ERROR: Failed to open SSH channel session";
    }

    if (ssh_channel_request_exec(channel, command.c_str()) != SSH_OK) {
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        return "ERROR: Failed to execute command";
    }

    char buffer[4096];
    int nbytes;
    std::string result;
    std::string stderr_output;

    while ((nbytes = ssh_channel_read(channel, buffer, sizeof(buffer), 0)) > 0)
        result.append(buffer, nbytes);

    while ((nbytes = ssh_channel_read(channel, buffer, sizeof(buffer), 1)) > 0)
        stderr_output.append(buffer, nbytes);

    if (!stderr_output.empty())
        result += "\n[STDERR]\n" + stderr_output;

    ssh_channel_send_eof(channel);
    ssh_channel_close(channel);
    ssh_channel_free(channel);
    return result;
}

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------
std::string run_ssh_command(
    const std::string& host,
    const std::string& user,
    const std::string& password,
    const std::string& command,
    int port,
    const std::string& private_key_path)
{
    ssh_session session = ssh_new();
    if (!session) return "ERROR: Failed to create SSH session";

    ssh_options_set(session, SSH_OPTIONS_HOST, host.c_str());
    ssh_options_set(session, SSH_OPTIONS_USER, user.c_str());
    ssh_options_set(session, SSH_OPTIONS_PORT, &port);

    int verbosity = SSH_LOG_NOLOG;
    ssh_options_set(session, SSH_OPTIONS_LOG_VERBOSITY, &verbosity);

    if (ssh_connect(session) != SSH_OK) {
        std::string err = "SSH connection failed: ";
        err += ssh_get_error(session);
        ssh_free(session);
        return err;
    }

    bool authenticated = false;

    // --- Strategy 1: SSH agent + auto-discovered keys (~/.ssh/id_*) ---
    if (!authenticated) {
        int rc = ssh_userauth_publickey_auto(session, nullptr, nullptr);
        if (rc == SSH_AUTH_SUCCESS) {
            std::cout << "[SSH] Authenticated via public key (auto)\n";
            authenticated = true;
        }
    }

    // --- Strategy 2: Explicit private key file ---
    if (!authenticated && !private_key_path.empty()) {
        ssh_key priv_key = nullptr;
        if (ssh_pki_import_privkey_file(private_key_path.c_str(), nullptr, nullptr, nullptr, &priv_key) == SSH_OK) {
            if (ssh_userauth_publickey(session, nullptr, priv_key) == SSH_AUTH_SUCCESS) {
                std::cout << "[SSH] Authenticated via key file: " << private_key_path << "\n";
                authenticated = true;
            }
            ssh_key_free(priv_key);
        } else {
            std::cerr << "[SSH] Failed to load private key: " << private_key_path << "\n";
        }
    }

    // --- Strategy 3: Password fallback ---
    if (!authenticated && !password.empty()) {
        if (ssh_userauth_password(session, nullptr, password.c_str()) == SSH_AUTH_SUCCESS) {
            std::cout << "[SSH] Authenticated via password\n";
            authenticated = true;
        }
    }

    if (!authenticated) {
        std::string err = "Authentication failed (tried key + password): ";
        err += ssh_get_error(session);
        ssh_disconnect(session);
        ssh_free(session);
        return err;
    }

    std::string result = exec_on_session(session, command);
    ssh_disconnect(session);
    ssh_free(session);
    return result;
}

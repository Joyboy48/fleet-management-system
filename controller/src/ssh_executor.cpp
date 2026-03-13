#include "ssh_executor.h"
#include <libssh/libssh.h>
#include <iostream>
#include <string>

std::string run_ssh_command(
    const std::string& host,
    const std::string& user,
    const std::string& password,
    const std::string& command,
    int port)
{
    ssh_session session = ssh_new();
    if (!session) {
        return "ERROR: Failed to create SSH session";
    }

    // Configure session options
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

    if (ssh_userauth_password(session, nullptr, password.c_str()) != SSH_AUTH_SUCCESS) {
        std::string err = "Authentication failed: ";
        err += ssh_get_error(session);
        ssh_disconnect(session);
        ssh_free(session);
        return err;
    }

    ssh_channel channel = ssh_channel_new(session);
    if (!channel) {
        ssh_disconnect(session);
        ssh_free(session);
        return "ERROR: Failed to create SSH channel";
    }

    if (ssh_channel_open_session(channel) != SSH_OK) {
        ssh_channel_free(channel);
        ssh_disconnect(session);
        ssh_free(session);
        return "ERROR: Failed to open SSH channel session";
    }

    if (ssh_channel_request_exec(channel, command.c_str()) != SSH_OK) {
        ssh_channel_close(channel);
        ssh_channel_free(channel);
        ssh_disconnect(session);
        ssh_free(session);
        return "ERROR: Failed to execute command";
    }

    // Read stdout and stderr with a proper 4KB buffer
    char buffer[4096];
    int nbytes;
    std::string result;
    std::string stderr_output;

    // Read stdout
    while ((nbytes = ssh_channel_read(channel, buffer, sizeof(buffer), 0)) > 0) {
        result.append(buffer, nbytes);
    }

    // Read stderr
    while ((nbytes = ssh_channel_read(channel, buffer, sizeof(buffer), 1)) > 0) {
        stderr_output.append(buffer, nbytes);
    }

    if (!stderr_output.empty()) {
        result += "\n[STDERR]\n" + stderr_output;
    }

    // Clean channel shutdown
    ssh_channel_send_eof(channel);
    ssh_channel_close(channel);
    ssh_channel_free(channel);

    ssh_disconnect(session);
    ssh_free(session);

    return result;
}

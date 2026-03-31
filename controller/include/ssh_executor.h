#ifndef SSH_EXECUTOR_H
#define SSH_EXECUTOR_H

#include <string>

// Executes a remote command over SSH.
//
// Auth order:
//   1. SSH public-key auth via agent / ~/.ssh keys (libssh auto-discovery)
//   2. Explicit private key file if `private_key_path` is non-empty
//   3. Password auth if `password` is non-empty (fallback / legacy)
//
// Returns the combined stdout + stderr of the command, or an error message.
std::string run_ssh_command(
    const std::string& host,
    const std::string& user,
    const std::string& password,       // optional — empty = skip
    const std::string& command,
    int port = 22,
    const std::string& private_key_path = "" // optional explicit key file
);

#endif

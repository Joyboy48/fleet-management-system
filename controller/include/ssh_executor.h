#ifndef SSH_EXECUTOR_H
#define SSH_EXECUTOR_H

#include <string>

std::string run_ssh_command(
    const std::string& host,
    const std::string& user,
    const std::string& password,
    const std::string& command,
    int port = 22
);

#endif

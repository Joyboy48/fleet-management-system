#ifndef AUDIT_LOGGER_H
#define AUDIT_LOGGER_H

#include <string>
#include <mutex>

class AuditLogger {
public:
    explicit AuditLogger(const std::string& log_path);

    // Thread-safe: logs one JSON-line entry per SSH command execution
    void log_command(
        const std::string& api_user,   // X-API-Key identifier or "anonymous"
        const std::string& host,
        const std::string& command,
        const std::string& output
    );

    // Returns the last N entries as a JSON array string
    std::string get_entries(int limit = 50) const;

private:
    std::string log_path_;
    mutable std::mutex mutex_;
};

#endif

#ifndef AUDIT_LOGGER_H
#define AUDIT_LOGGER_H

#include <string>
#include <mutex>

// Append-only JSON-lines audit trail. Thread-safe.
class AuditLogger {
public:
    explicit AuditLogger(const std::string& log_path);

    // Generic event, e.g. action="command", "register", "delete", "auth_failed".
    // `result` is "success" / "failure" / "denied". `details` is free text and
    // is truncated to keep the log compact.
    void log_event(
        const std::string& actor,        // who: an API key identifier, never the key itself
        const std::string& remote_addr,  // client IP
        const std::string& action,
        const std::string& target,       // node name / host
        const std::string& result,
        const std::string& details = "",
        int exit_status = -1
    );

    // Returns the last N entries as a JSON array string
    std::string get_entries(int limit = 50) const;

private:
    std::string log_path_;
    mutable std::mutex mutex_;
};

#endif

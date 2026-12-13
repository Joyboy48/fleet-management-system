#include "infra/audit_logger.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <sstream>
#include <iostream>
#include <chrono>
#include <ctime>
#include <deque>

using json = nlohmann::json;

// Returns ISO-8601 UTC timestamp string.
// gmtime_r, not std::gmtime: gmtime returns a shared static buffer, which
// races when several request threads log at once (found by ThreadSanitizer).
static std::string utc_now() {
    std::time_t tt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    struct tm tm_buf{};
    gmtime_r(&tt, &tm_buf);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm_buf);
    return buf;
}

AuditLogger::AuditLogger(const std::string& log_path)
    : log_path_(log_path) {}

void AuditLogger::log_event(
    const std::string& actor,
    const std::string& remote_addr,
    const std::string& action,
    const std::string& target,
    const std::string& result,
    const std::string& details,
    int exit_status)
{
    json entry = {
        {"timestamp",   utc_now()},
        {"actor",       actor},
        {"remote_addr", remote_addr},
        {"action",      action},
        {"target",      target},
        {"result",      result},
        // Truncate to keep the log compact; replace invalid UTF-8 from remote output
        {"details",     details.substr(0, 512)}
    };
    if (exit_status >= 0) entry["exit_status"] = exit_status;

    std::string line = entry.dump(-1, ' ', false, json::error_handler_t::replace);

    std::lock_guard<std::mutex> lock(mutex_);
    std::ofstream f(log_path_, std::ios::app);
    if (!f.is_open()) {
        std::cerr << "[AUDIT] Cannot open audit log: " << log_path_ << "\n";
        return;
    }
    f << line << "\n";
    std::cout << "[AUDIT] " << action << " " << target << " by " << actor
              << " from " << remote_addr << " -> " << result << "\n";
}

std::string AuditLogger::get_entries(int limit) const {
    std::lock_guard<std::mutex> lock(mutex_);

    std::ifstream f(log_path_);
    if (!f.is_open()) {
        return "[]";
    }

    std::deque<std::string> lines;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty()) {
            lines.push_back(line);
            if ((int)lines.size() > limit) {
                lines.pop_front();
            }
        }
    }

    json result = json::array();
    for (auto& l : lines) {
        try {
            result.push_back(json::parse(l));
        } catch (...) {
            // Skip malformed lines
        }
    }
    return result.dump(4);
}

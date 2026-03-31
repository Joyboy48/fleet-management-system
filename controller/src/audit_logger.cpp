#include "audit_logger.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <sstream>
#include <iostream>
#include <chrono>
#include <ctime>
#include <deque>

using json = nlohmann::json;

// Returns ISO-8601 UTC timestamp string
static std::string utc_now() {
    auto now = std::chrono::system_clock::now();
    std::time_t tt = std::chrono::system_clock::to_time_t(now);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&tt));
    return buf;
}

AuditLogger::AuditLogger(const std::string& log_path)
    : log_path_(log_path) {}

void AuditLogger::log_command(
    const std::string& api_user,
    const std::string& host,
    const std::string& command,
    const std::string& output)
{
    std::lock_guard<std::mutex> lock(mutex_);

    // Truncate output to 512 chars to keep log compact
    std::string snippet = output.substr(0, 512);

    json entry = {
        {"timestamp", utc_now()},
        {"user",      api_user},
        {"host",      host},
        {"command",   command},
        {"output",    snippet}
    };

    std::ofstream f(log_path_, std::ios::app);
    if (!f.is_open()) {
        std::cerr << "[AUDIT] Cannot open audit log: " << log_path_ << "\n";
        return;
    }
    f << entry.dump() << "\n";
    std::cout << "[AUDIT] Logged command on " << host << " by " << api_user << "\n";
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

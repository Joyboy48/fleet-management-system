#pragma once

#include <mutex>
#include <string>
#include <vector>

// Maintains Prometheus' file_sd targets file (a JSON array of
// {"targets": ["ip:port"], "labels": {...}}). Writes are atomic
// (temp file + rename) and serialised, so Prometheus never reads a
// half-written file and concurrent API calls can't lose updates.
class PrometheusTargets {
public:
    explicit PrometheusTargets(std::string path);

    // Returns true if the file changed.
    bool add(const std::string& ip, int port);
    bool remove(const std::string& ip, int port);

    std::vector<std::string> list() const;
    const std::string& path() const { return path_; }

private:
    std::string        path_;
    mutable std::mutex mutex_;
};

#include "app/config.h"
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>

static std::string env_or(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    return (v && v[0] != '\0') ? std::string(v) : fallback;
}

static bool env_flag(const char* name) {
    std::string v = env_or(name, "");
    return v == "1" || v == "true" || v == "yes";
}

static bool parse_int(const std::string& s, int min, int max, int& out) {
    try {
        size_t idx = 0;
        int v = std::stoi(s, &idx);
        if (idx != s.size() || v < min || v > max) return false;
        out = v;
        return true;
    } catch (...) {
        return false;
    }
}

// http(s)://host[...] with no whitespace, quotes or angle brackets.
static bool is_web_url(const std::string& url) {
    const bool scheme = url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
    if (!scheme || url.size() > 2048) return false;
    const size_t host_at = url.find("://") + 3;
    if (host_at >= url.size()) return false;
    for (unsigned char c : url) {
        if (c <= 0x20 || c >= 0x7f || c == '"' || c == '\'' || c == '<' || c == '>' || c == '`' || c == '\\') {
            return false;
        }
    }
    return true;
}

bool load_config_from_env(Config& cfg, std::string& error) {
    cfg.bind_addr     = env_or("FLEET_BIND_ADDR", cfg.bind_addr);
    cfg.cors_origin   = env_or("FLEET_CORS_ORIGIN", cfg.cors_origin);
    cfg.api_key       = env_or("FLEET_API_KEY", "");
    cfg.allow_no_auth = env_flag("FLEET_ALLOW_NO_AUTH");

    // FLEET_API_KEY_FILE: read the key from a file (Docker/Kubernetes secrets),
    // so it never appears in the environment or `docker inspect`.
    const std::string key_file = env_or("FLEET_API_KEY_FILE", "");
    if (!key_file.empty()) {
        if (!cfg.api_key.empty()) {
            error = "set only one of FLEET_API_KEY and FLEET_API_KEY_FILE";
            return false;
        }
        std::ifstream in(key_file);
        if (!in.is_open()) {
            error = "FLEET_API_KEY_FILE cannot be read: " + key_file;
            return false;
        }
        std::getline(in, cfg.api_key);
        // Tolerate a trailing newline or CR from `echo` and editors.
        while (!cfg.api_key.empty() && std::isspace(static_cast<unsigned char>(cfg.api_key.back()))) {
            cfg.api_key.pop_back();
        }
    }

    std::string port = env_or("FLEET_PORT", "");
    if (!port.empty() && !parse_int(port, 1, 65535, cfg.port)) {
        error = "FLEET_PORT must be an integer in 1-65535";
        return false;
    }

    if (cfg.api_key.empty() && !cfg.allow_no_auth) {
        error = "FLEET_API_KEY is not set. Set it (min 16 chars), or set "
                "FLEET_ALLOW_NO_AUTH=1 for local development only.";
        return false;
    }
    if (!cfg.api_key.empty() && cfg.api_key.size() < 16) {
        error = "FLEET_API_KEY is too short (min 16 chars). Generate one with: openssl rand -hex 24";
        return false;
    }

    cfg.ssh_key_path       = env_or("FLEET_SSH_KEY", "");
    cfg.allow_ssh_password = env_flag("FLEET_ALLOW_SSH_PASSWORD");

    std::string home = env_or("HOME", "");
    cfg.ssh_known_hosts = env_or("FLEET_SSH_KNOWN_HOSTS",
                                 home.empty() ? "" : home + "/.ssh/known_hosts");

    cfg.ssh_host_key_policy = env_or("FLEET_SSH_HOST_KEY_POLICY", cfg.ssh_host_key_policy);
    if (cfg.ssh_host_key_policy != "strict" && cfg.ssh_host_key_policy != "accept-new") {
        error = "FLEET_SSH_HOST_KEY_POLICY must be 'strict' or 'accept-new'";
        return false;
    }

    cfg.runbooks_path = env_or("FLEET_RUNBOOKS", "");
    cfg.chaos_enabled = env_flag("FLEET_CHAOS");
    cfg.chaos_path    = env_or("FLEET_CHAOS_FILE", "");

    std::string interval = env_or("FLEET_HEALTH_INTERVAL", "");
    if (!interval.empty() && !parse_int(interval, 1, 300, cfg.health_interval_sec)) {
        error = "FLEET_HEALTH_INTERVAL must be an integer number of seconds in 1-300";
        return false;
    }

    std::string timeout = env_or("FLEET_SSH_TIMEOUT", "");
    if (!timeout.empty() && !parse_int(timeout, 1, 3600, cfg.ssh_timeout_sec)) {
        error = "FLEET_SSH_TIMEOUT must be an integer number of seconds in 1-3600";
        return false;
    }

    cfg.dashboard_dir  = env_or("FLEET_DASHBOARD_DIR", "");
    cfg.prometheus_url = env_or("FLEET_PROMETHEUS_URL", cfg.prometheus_url);
    cfg.grafana_url    = env_or("FLEET_GRAFANA_URL", cfg.grafana_url);
    // The dashboard puts these in links and fetches; only plain web URLs.
    if (!is_web_url(cfg.prometheus_url)) {
        error = "FLEET_PROMETHEUS_URL must be an http:// or https:// URL";
        return false;
    }
    if (!is_web_url(cfg.grafana_url)) {
        error = "FLEET_GRAFANA_URL must be an http:// or https:// URL";
        return false;
    }
    return true;
}

#ifndef CONFIG_H
#define CONFIG_H

#include <string>

// Runtime configuration, loaded once at startup from environment variables.
// Defaults are secure: auth required, localhost-only bind, strict SSH host
// key checking, no SSH password auth.
struct Config {
    // --- HTTP API ---
    std::string bind_addr   = "127.0.0.1";             // FLEET_BIND_ADDR
    int         port        = 8000;                    // FLEET_PORT
    std::string cors_origin = "http://localhost:8000"; // FLEET_CORS_ORIGIN
    std::string api_key;                               // FLEET_API_KEY or FLEET_API_KEY_FILE (required)
    bool        allow_no_auth = false;                 // FLEET_ALLOW_NO_AUTH=1 (dev only)

    // --- SSH ---
    std::string ssh_key_path;                          // FLEET_SSH_KEY (controller-side private key)
    std::string ssh_known_hosts;                       // FLEET_SSH_KNOWN_HOSTS (default: ~/.ssh/known_hosts)
    std::string ssh_host_key_policy = "strict";        // FLEET_SSH_HOST_KEY_POLICY: strict | accept-new
    bool        allow_ssh_password  = false;           // FLEET_ALLOW_SSH_PASSWORD=1
    int         ssh_timeout_sec     = 30;              // FLEET_SSH_TIMEOUT

    // --- Health checks ---
    int         health_interval_sec = 5;               // FLEET_HEALTH_INTERVAL (1-300)

    // --- Self-healing ---
    std::string runbooks_path;                         // FLEET_RUNBOOKS (default: controller/config/runbooks.json)

    // --- Chaos (off unless explicitly enabled) ---
    bool        chaos_enabled = false;                 // FLEET_CHAOS=1
    std::string chaos_path;                            // FLEET_CHAOS_FILE (default: controller/config/chaos.json)

    // --- Dashboard ---
    std::string dashboard_dir;                                 // FLEET_DASHBOARD_DIR (default: dashboard/dist)
    std::string prometheus_url = "http://localhost:9090";      // FLEET_PROMETHEUS_URL, as the browser reaches it
    std::string grafana_url    = "http://localhost:3001";      // FLEET_GRAFANA_URL, as the browser reaches it
};

// Parses the environment. On invalid configuration, writes the reason to
// `error` and returns false.
bool load_config_from_env(Config& cfg, std::string& error);

#endif

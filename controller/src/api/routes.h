#pragma once

namespace httplib { class Server; }

struct Config;
class NodeRegistry;
class PrometheusTargets;
class AuditLogger;
class MetricsRegistry;
class AuthGuard;
class RemediationEngine;
class ChaosEngine;
class EventBus;

// Everything the HTTP handlers need. Owned by main(); must outlive the server.
struct AppContext {
    const Config&      cfg;
    NodeRegistry&      registry;
    PrometheusTargets& targets;
    AuditLogger&       audit;
    MetricsRegistry&   metrics;
    AuthGuard&         auth;
    RemediationEngine& remediation;
    ChaosEngine*       chaos  = nullptr;   // null unless FLEET_CHAOS=1
    EventBus*          events = nullptr;   // live /events stream
};

// Registers the REST API, CORS and security headers on `server`.
void register_routes(httplib::Server& server, AppContext& ctx);

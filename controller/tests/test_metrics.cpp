#include "infra/metrics.h"

#include <gtest/gtest.h>

TEST(Metrics, RendersPrometheusTextFormat) {
    MetricsRegistry m;
    m.increment_http_requests();
    m.increment_http_requests();
    m.increment_ssh_commands();
    m.set_nodes(5, 3);

    std::string out = m.render();
    EXPECT_NE(out.find("# TYPE fleet_nodes_total gauge"), std::string::npos);
    EXPECT_NE(out.find("fleet_nodes_total 5\n"), std::string::npos);
    EXPECT_NE(out.find("fleet_nodes_up 3\n"), std::string::npos);
    EXPECT_NE(out.find("# TYPE fleet_http_requests_total counter"), std::string::npos);
    EXPECT_NE(out.find("fleet_http_requests_total 2\n"), std::string::npos);
    EXPECT_NE(out.find("fleet_ssh_commands_total 1\n"), std::string::npos);
}

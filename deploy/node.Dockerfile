# A demo fleet node: node_exporter (what the fleet monitors) plus sshd (how
# the controller fixes it). Key-only SSH for one unprivileged user, "fleet".
FROM quay.io/prometheus/node-exporter:v1.8.2 AS exporter

FROM ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        openssh-server procps \
    && rm -rf /var/lib/apt/lists/* /etc/ssh/ssh_host_* \
    && useradd --create-home --shell /bin/bash fleet \
    && usermod -p '*' fleet \
    && mkdir -p /run/sshd

COPY --from=exporter /bin/node_exporter /usr/local/bin/node_exporter
COPY deploy/node/sshd_config /etc/ssh/sshd_config
COPY deploy/node/fleet-start-exporter deploy/node/fleet-chaos deploy/node/entrypoint.sh /usr/local/bin/
RUN chmod 755 /usr/local/bin/fleet-start-exporter /usr/local/bin/fleet-chaos /usr/local/bin/entrypoint.sh

EXPOSE 22 9100
ENTRYPOINT ["/usr/local/bin/entrypoint.sh"]

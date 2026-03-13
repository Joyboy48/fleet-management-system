#!/bin/bash

echo "Installing dependencies..."

sudo apt update

sudo apt install -y \
docker.io \
grafana \
libssh-dev \
g++ \
make

echo "Setup complete"

#!/bin/bash

cd "$(dirname "$0")"

g++ src/main.cpp src/ssh_executor.cpp src/health_checker.cpp \
-Iinclude -o controller -lssh -pthread

echo "Controller built successfully"

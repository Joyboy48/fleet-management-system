cmake_minimum_required(VERSION 3.18)
project(fleet_controller VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(FLEET_BUILD_TESTS "Build unit tests (GoogleTest)" OFF)
option(FLEET_WERROR      "Treat warnings as errors"     OFF)
set(FLEET_SANITIZE "" CACHE STRING
    "Sanitizers to enable: address,undefined | thread | empty for none")

# ── Dependencies ────────────────────────────────────────────────────────────
find_package(Threads REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(nlohmann_json 3 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBSSH REQUIRED IMPORTED_TARGET libssh)

# ── Compiler flags ──────────────────────────────────────────────────────────
add_library(fleet_flags INTERFACE)
target_compile_options(fleet_flags INTERFACE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
if(FLEET_WERROR)
  target_compile_options(fleet_flags INTERFACE -Werror)
endif()
if(FLEET_SANITIZE)
  message(STATUS "Sanitizers: ${FLEET_SANITIZE}")
  target_compile_options(fleet_flags INTERFACE -fsanitize=${FLEET_SANITIZE} -fno-omit-frame-pointer -g)
  target_link_options(fleet_flags INTERFACE -fsanitize=${FLEET_SANITIZE})
endif()

# ── Core library: everything except main(), so tests can link it ───────────
add_library(fleet_core STATIC
  src/app/config.cpp
  src/core/validation.cpp
  src/core/node_registry.cpp
  src/core/health_monitor.cpp
  src/core/runbook.cpp
  src/core/remediation_engine.cpp
  src/core/chaos.cpp
  src/infra/node_store.cpp
  src/infra/ssh_executor.cpp
  src/infra/prometheus_targets.cpp
  src/infra/audit_logger.cpp
  src/infra/metrics.cpp
  src/infra/runbook_loader.cpp
  src/infra/action_executor.cpp
  src/api/auth_guard.cpp
  src/api/alert_webhook.cpp
  src/infra/chaos_loader.cpp
  src/api/json_views.cpp
  src/infra/event_bus.cpp
  src/api/routes.cpp
)
target_include_directories(fleet_core PUBLIC src)
# SYSTEM: don't report warnings from the vendored single-header httplib
target_include_directories(fleet_core SYSTEM PUBLIC third_party)
target_link_libraries(fleet_core
  PUBLIC  fleet_flags Threads::Threads nlohmann_json::nlohmann_json
  PRIVATE SQLite::SQLite3 PkgConfig::LIBSSH)

add_executable(controller src/main.cpp)
target_link_libraries(controller PRIVATE fleet_core)

# ── Tests ───────────────────────────────────────────────────────────────────
if(FLEET_BUILD_TESTS)
  enable_testing()
  find_package(GTest QUIET)
  if(NOT GTest_FOUND)
    include(FetchContent)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
  endif()

  add_executable(fleet_tests
    tests/test_validation.cpp
    tests/test_auth_guard.cpp
    tests/test_node_store.cpp
    tests/test_node_registry.cpp
    tests/test_health_monitor.cpp
    tests/test_prometheus_targets.cpp
    tests/test_audit_logger.cpp
    tests/test_config.cpp
    tests/test_metrics.cpp
    tests/test_runbook.cpp
    tests/test_remediation_engine.cpp
    tests/test_action_executor.cpp
    tests/test_alert_webhook.cpp
    tests/test_chaos.cpp
    tests/test_event_bus.cpp
    tests/test_json_views.cpp
  )
  target_link_libraries(fleet_tests PRIVATE fleet_core SQLite::SQLite3 GTest::gtest_main)
  target_compile_definitions(fleet_tests PRIVATE FLEET_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
  include(GoogleTest)
  # PRE_TEST: list tests when ctest runs (not at build time), so sanitizer
  # wrappers like setarch also apply to discovery.
  gtest_discover_tests(fleet_tests DISCOVERY_TIMEOUT 30 DISCOVERY_MODE PRE_TEST)
endif()

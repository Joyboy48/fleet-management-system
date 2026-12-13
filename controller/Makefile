# Thin wrapper around CMake so `make` keeps working for scripts and muscle memory.
#
#   make            build ./controller (release with debug info)
#   make test       build and run the unit tests
#   make asan       unit tests with AddressSanitizer + UndefinedBehaviorSanitizer
#   make tsan       unit tests with ThreadSanitizer
#   make clean

BUILD_DIR ?= build
JOBS      ?= $(shell nproc 2>/dev/null || echo 4)

all:
	cmake -S . -B $(BUILD_DIR)
	cmake --build $(BUILD_DIR) --target controller -j $(JOBS)
	cp $(BUILD_DIR)/controller ./controller

test:
	cmake -S . -B $(BUILD_DIR) -DFLEET_BUILD_TESTS=ON
	cmake --build $(BUILD_DIR) -j $(JOBS)
	ctest --test-dir $(BUILD_DIR) --output-on-failure

asan:
	cmake -S . -B build-asan -DFLEET_BUILD_TESTS=ON -DFLEET_SANITIZE=address,undefined
	cmake --build build-asan -j $(JOBS)
	UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 ctest --test-dir build-asan --output-on-failure

# setarch -R disables address randomisation for the test run: newer kernels
# use more ASLR bits than ThreadSanitizer's memory layout allows.
tsan:
	cmake -S . -B build-tsan -DFLEET_BUILD_TESTS=ON -DFLEET_SANITIZE=thread
	cmake --build build-tsan -j $(JOBS)
	TSAN_OPTIONS=halt_on_error=1 setarch $$(uname -m) -R ctest --test-dir build-tsan --output-on-failure

clean:
	rm -rf $(BUILD_DIR) build-asan build-tsan controller

.PHONY: all test asan tsan clean

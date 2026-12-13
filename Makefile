# memgov: POSIX build for Linux, macOS and WSL.
#
# The QNX programs need the QNX SDP 8.0 environment in the shell:  source ~/qnx800/qnxsdp-env.sh
# Targets:
#   make qnx [ARCH=x86_64|aarch64le]   memgov, memgov-guard, memgovctl, agent, supervisor, workloads, target tests
#                                      -> .build/qnx (x86_64) or .build/qnx-aarch64le
#   make host                          portable host programs and unit tests (needs gcc; g++ for the C++ tests)
#   make studio                        memgov-studio (C++17, cmake; HiGHS is fetched on the first build) -> .build/studio
#   make test                          host C/C++ tests and the studio tests
#   make clean
#
# The flags are the same as scripts/build-qnx.ps1 (warnings are errors).

ARCH            ?= x86_64
QCC             ?= qcc
QXX             ?= q++
CC              ?= gcc
CXX             ?= g++

QOUT  := .build/qnx$(if $(filter-out x86_64,$(ARCH)),-$(ARCH),)
HOUT  := .build/host
CFLAGS_COMMON := -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-format-truncation
QFLAGS := -Vgcc_nto$(ARCH) $(CFLAGS_COMMON)
QCXXFLAGS := -Vgcc_nto$(ARCH) -std=c++14 -O2 -Wall -Wextra -Werror -Wno-format-truncation

# static programs; memgov-agent (libsocket) and memgov-identify (libpci) are linked dynamically
QNX_STATIC := \
  memgov:src/memgov/memgov.c \
  memgovctl:src/memgov/memgovctl.c \
  memgov-guard:src/memgov/memgov_guard.c \
  memload:src/demo/memload.c \
  ota-verify:src/demo/ota_verify.c \
  cluster:src/demo/cluster.c \
  nav-cache:src/demo/nav_cache.c \
  tile-service:src/demo/tile_service.c \
  mem-hog:src/demo/mem_hog.c \
  memgov_rules_test:tests/memgov_rules_test.c \
  memgov_policy_test:tests/memgov_policy_test.c

.PHONY: qnx host studio test clean help

help:
	@sed -n '2,12p' Makefile

qnx:
	@mkdir -p $(QOUT)
	@command -v $(QCC) >/dev/null || { echo "qcc not found: source qnxsdp-env.sh first"; exit 1; }
	@set -e; for e in $(QNX_STATIC); do n=$${e%%:*}; s=$${e#*:}; \
	  echo "+ $(QCC) $$s -> $(QOUT)/$$n"; $(QCC) $(QFLAGS) -static $$s -o $(QOUT)/$$n; done
	$(QCC) $(QFLAGS) src/memgov/memgov_identify.c -o $(QOUT)/memgov-identify -lpci
	$(QCC) $(QFLAGS) src/agent/memgov_agent.c -o $(QOUT)/memgov-agent -lsocket
	$(QCC) $(QFLAGS) -static src/supervisor/memgov_supervisor.c -o $(QOUT)/memgov-supervisor -lm
	$(QCC) $(QFLAGS) -static tests/memgov_agent_test.c -o $(QOUT)/memgov_agent_test -lm
	$(QXX) $(QCXXFLAGS) -static src/workloads/memory_workload.cpp -o $(QOUT)/memory_workload
	$(QCC) $(QFLAGS) -static src/sdv/surround_view.c -o $(QOUT)/surround-view -lm
	$(QCC) $(QFLAGS) -static src/sdv/nav_maps.c -o $(QOUT)/nav-maps
	$(QCC) $(QFLAGS) -static src/sdv/assistant.c -o $(QOUT)/assistant
	$(QCC) $(QFLAGS) src/sdv/fleet_sync.c -o $(QOUT)/fleet-sync -llzma
	$(QCC) $(QFLAGS) src/sdv/ota_agent.c -o $(QOUT)/ota-agent -lcrypto -lz
	@echo "Built into $(QOUT)"

host:
	@mkdir -p $(HOUT)
	$(CC) $(CFLAGS_COMMON) src/supervisor/memgov_supervisor.c -o $(HOUT)/memgov-supervisor -lpthread -lm
	$(CC) $(CFLAGS_COMMON) src/tools/memgov_learn_report.c -o $(HOUT)/memgov-learn-report
	$(CC) $(CFLAGS_COMMON) src/memgov/memgov_identify.c -o $(HOUT)/memgov-identify
	$(CC) $(CFLAGS_COMMON) tests/memgov_policy_test.c -o $(HOUT)/memgov_policy_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_rules_test.c -o $(HOUT)/memgov_rules_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_agent_test.c -o $(HOUT)/memgov_agent_test -lm
	$(CC) $(CFLAGS_COMMON) tests/memgov_platform_test.c -o $(HOUT)/memgov_platform_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_ai_modes_test.c -o $(HOUT)/memgov_ai_modes_test
	@if command -v $(CXX) >/dev/null; then set -e; for t in bounded_cache buffer_pool workload_telemetry; do \
	  $(CXX) -std=c++17 -Wall -Wextra -Werror tests/$$t.cpp -o $(HOUT)/cpp_$$t; done; fi

studio:
	cmake -S host/memgov-studio -B .build/studio -DCMAKE_BUILD_TYPE=Release
	cmake --build .build/studio -j

test: host studio
	$(HOUT)/memgov_policy_test
	$(HOUT)/memgov_rules_test
	$(HOUT)/memgov_agent_test
	$(HOUT)/memgov_platform_test tests/fixtures/platform
	@mkdir -p $(HOUT)/ai-modes
	$(HOUT)/memgov_ai_modes_test $(HOUT)/memgov-supervisor tests/fixtures/ai-replay.ndjson $(HOUT)/ai-modes
	@if [ -x $(HOUT)/cpp_bounded_cache ]; then $(HOUT)/cpp_bounded_cache && $(HOUT)/cpp_buffer_pool && $(HOUT)/cpp_workload_telemetry >/dev/null; fi
	.build/studio/studio_test

clean:
	rm -rf .build/qnx .build/qnx-aarch64le $(HOUT) .build/studio

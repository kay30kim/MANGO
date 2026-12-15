# memgov: POSIX build for Linux, macOS and WSL.
#
# The QNX programs need the QNX SDP 8.0 environment in the shell:  source ~/qnx800/qnxsdp-env.sh
# Targets:
#   make qnx [ARCH=x86_64|aarch64le]   memgov, memgov-guard, memgovctl, memgov-run, agent, supervisor, workloads, target tests
#                                      -> .build/qnx (x86_64) or .build/qnx-aarch64le
#   make host                          portable host programs and unit tests (needs gcc)
#   make studio                        memgov-studio (C++17, cmake; HiGHS is fetched on the first build) -> .build/studio
#   make test                          host C tests and the studio tests
#   make clean
#
# The flags are the same as scripts/build-qnx.ps1 (warnings are errors).

ARCH            ?= x86_64
QCC             ?= qcc
CC              ?= gcc

QOUT  := .build/qnx$(if $(filter-out x86_64,$(ARCH)),-$(ARCH),)
HOUT  := .build/host
CFLAGS_COMMON := -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-format-truncation
QFLAGS := -Vgcc_nto$(ARCH) $(CFLAGS_COMMON)

# Static programs. The local controller and agent use shared libsocket, identify uses libpci.
QNX_STATIC := \
  memgov:src/memgov/memgov.c \
  memgovctl:src/memgov/memgovctl.c \
  memgov-run:src/runtime/memgov_run.c \
  memgov-guard:src/memgov/memgov_guard.c \
  memload:src/demo/memload.c \
  ota-verify:src/demo/ota_verify.c \
  cluster:src/demo/cluster.c \
  nav-cache:src/demo/nav_cache.c \
  tile-service:src/demo/tile_service.c \
  mem-hog:src/demo/mem_hog.c \
  memgov_rules_test:tests/memgov_rules_test.c \
  memgov_policy_test:tests/memgov_policy_test.c \
  memgov_integration_test:tests/memgov_integration_test.c \
  memgov-status-bench:tests/memgov_status_bench.c \
  memgov-run-test:tests/memgov_run_test.c \
  memory_workload:src/workloads/memory_workload.c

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
	$(QCC) $(QFLAGS) src/tools/memgov_session_main.c -o $(QOUT)/memgov-session -lsocket
	$(QCC) $(QFLAGS) tests/memgov_session_test.c -o $(QOUT)/memgov_session_test -lsocket
	$(QCC) $(QFLAGS) src/supervisor/memgov_supervisor.c -o $(QOUT)/memgov-supervisor -lsocket -lm
	$(QCC) $(QFLAGS) -static tests/memgov_agent_test.c -o $(QOUT)/memgov_agent_test -lm
	$(QCC) $(QFLAGS) tests/memgov_advisor_test.c -o $(QOUT)/memgov-advisor-test -lsocket -lm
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
	$(CC) $(CFLAGS_COMMON) src/tools/memgov_session_main.c -o $(HOUT)/memgov-session
	$(CC) $(CFLAGS_COMMON) tests/memgov_session_test.c -o $(HOUT)/memgov_session_test
	@mkdir -p $(HOUT)/web
	cp host/memgov-studio/web/index.html $(HOUT)/web/
	$(CC) $(CFLAGS_COMMON) src/memgov/memgov_identify.c -o $(HOUT)/memgov-identify
	$(CC) $(CFLAGS_COMMON) tests/memgov_policy_test.c -o $(HOUT)/memgov_policy_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_rules_test.c -o $(HOUT)/memgov_rules_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_agent_test.c -o $(HOUT)/memgov_agent_test -lm
	$(CC) $(CFLAGS_COMMON) tests/memgov_platform_test.c -o $(HOUT)/memgov_platform_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_ai_modes_test.c -o $(HOUT)/memgov_ai_modes_test
	$(CC) $(CFLAGS_COMMON) tests/memgov_solver_test.c -o $(HOUT)/memgov_solver_test -lm
	$(CC) $(CFLAGS_COMMON) tests/memgov_advisor_test.c -o $(HOUT)/memgov_advisor_test -lpthread -lm
	@set -e; for t in bounded_cache buffer_pool workload_telemetry; do $(CC) $(CFLAGS_COMMON) tests/$$t.c -o $(HOUT)/$${t}_test; done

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
	$(HOUT)/memgov_solver_test
	$(HOUT)/memgov_session_test $(HOUT)/session-tests
	$(HOUT)/memgov_advisor_test
	$(HOUT)/bounded_cache_test && $(HOUT)/buffer_pool_test && $(HOUT)/workload_telemetry_test
	.build/studio/studio_test

clean:
	rm -rf .build/qnx .build/qnx-aarch64le $(HOUT) .build/studio

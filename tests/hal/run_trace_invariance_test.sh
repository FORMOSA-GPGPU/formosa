#!/usr/bin/env bash

# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
#
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

# Tracing must not change simulated timing. Run one HAL workload against the
# daemon three times: with every system.trace switch on and command labels
# sent, again with every statistic also sampled, and with every switch off and
# no labels. Then require the same end time and identical
# statistics, and report what sampling added to the wall time. In a Perfetto
# build, the fourth argument is the hal-trace-slice-check binary, the traced
# run's memory copies must be slices named by the label, and the sampled run
# must have written counter tracks.

DAEMON_EXEC=${1:?Daemon executable (lv) not provided}
DAEMON_LUA=${2:?Daemon lua script (daemon.lua) not provided}
TEST_EXEC=${3:?Test executable not provided}
TRACE_CHECK=${4:-}
LABEL=trace-invariance-copy

# Socket paths must stay short, so keep the work directory under TMPDIR.
WORK=$(mktemp -d "${TMPDIR:-/tmp}/formosa-trace.XXXXXX")
DAEMON_PID=
cleanup() {
  if [ -n "${DAEMON_PID}" ]; then
    kill "${DAEMON_PID}" 2>/dev/null || true
    wait "${DAEMON_PID}" 2>/dev/null || true
  fi
  rm -rf "${WORK}"
}
trap cleanup EXIT
cat >"${WORK}/trace_on.lua" <<'EOF'
return { trace = { commands = true, dma = true, cache_operations = true, wg_slots = true } }
EOF
cat >"${WORK}/trace_sampled.lua" <<'EOF'
return {
  trace = {
    commands = true,
    dma = true,
    cache_operations = true,
    wg_slots = true,
    stats = {
      period_cycles = 100,
      select = { "**" },
    },
  },
}
EOF
cat >"${WORK}/trace_off.lua" <<'EOF'
return { trace = { commands = false, dma = false, cache_operations = false, wg_slots = false } }
EOF

run() {
  local dir=$1 system_config=$2 label=$3
  mkdir -p "${dir}"
  local start=${EPOCHREALTIME}
  export AGENT_SOCKET_PATH="${dir}/agent.sock"
  # The test reaches this daemon over lv, whatever backend the caller names.
  export FORMOSA_REAL=lv
  (cd "${dir}" && exec "${DAEMON_EXEC}" "${DAEMON_LUA}" --stats "${dir}/stats.toml" \
    --system-config "${system_config}") >"${dir}/daemon.log" 2>&1 &
  DAEMON_PID=$!
  for _ in $(seq 30); do
    [ -S "${AGENT_SOCKET_PATH}" ] && break
    if ! kill -0 "${DAEMON_PID}" 2>/dev/null; then
      cat "${dir}/daemon.log"
      echo "Error: daemon died unexpectedly"
      exit 1
    fi
    sleep 1
  done
  if [ -n "${label}" ]; then
    FORMOSA_HAL_TEST_LABEL="${label}" "${TEST_EXEC}"
  else
    env -u FORMOSA_HAL_TEST_LABEL "${TEST_EXEC}"
  fi
  # HAL cleanup sends Terminate; the daemon then ends the simulation and writes
  # its statistics and trace.
  wait "${DAEMON_PID}"
  DAEMON_PID=
  if [ ! -s "${dir}/stats.toml" ]; then
    cat "${dir}/daemon.log"
    echo "Error: the daemon wrote no statistics"
    exit 1
  fi
  awk -v start="${start}" -v end="${EPOCHREALTIME}" \
    'BEGIN { printf "%.1f\n", end - start }' >"${dir}/wall_seconds"
}

run "${WORK}/traced" "${WORK}/trace_on.lua" "${LABEL}"
run "${WORK}/sampled" "${WORK}/trace_sampled.lua" "${LABEL}"
run "${WORK}/untraced" "${WORK}/trace_off.lua" ""

# Event counters alone miss a uniform delay, so compare when each run ended.
stop_time() {
  sed -n 's/.*\[ *\([0-9]*\) ns\].*Simulation stops.*/\1/p' "$1/daemon.log" | tail -n 1
}
UNTRACED_END=$(stop_time "${WORK}/untraced")
for run in traced sampled; do
  END=$(stop_time "${WORK}/${run}")
  if [ -z "${END}" ] || [ "${END}" != "${UNTRACED_END}" ]; then
    echo "Error: simulation ended at ${END:-?} ns ${run}, ${UNTRACED_END:-?} ns untraced"
    exit 1
  fi
  if ! cmp -s "${WORK}/${run}/stats.toml" "${WORK}/untraced/stats.toml"; then
    diff -u "${WORK}/untraced/stats.toml" "${WORK}/${run}/stats.toml" || true
    echo "Error: the ${run} run changed the simulation statistics"
    exit 1
  fi
done

if [ -n "${TRACE_CHECK}" ]; then
  if [ ! -s "${WORK}/traced/daemon.pftrace" ]; then
    echo "Error: the traced run of a Perfetto build wrote no trace"
    exit 1
  fi
  if ! "${TRACE_CHECK}" "${WORK}/traced/daemon.pftrace" "Memory copies" "${LABEL}"; then
    echo "Error: the traced run did not name its memory copies with the HAL label"
    exit 1
  fi
  # The sampled run's trace names a counter track after a sampled formula.
  if ! grep -a -q "hit_rate" "${WORK}/sampled/daemon.pftrace"; then
    echo "Error: the sampled run of a Perfetto build wrote no statistics counter tracks"
    exit 1
  fi
fi
echo "Tracing kept the statistics and the end time (${UNTRACED_END} ns) identical"
echo "Wall time: $(cat "${WORK}/traced/wall_seconds") s traced," \
  "$(cat "${WORK}/sampled/wall_seconds") s also sampled," \
  "$(cat "${WORK}/untraced/wall_seconds") s untraced"

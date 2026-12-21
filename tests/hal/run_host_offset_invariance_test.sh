#!/usr/bin/env bash

# SPDX-FileCopyrightText: 2026 CASLab, National Cheng Kung University
#
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

# Where a host buffer starts within a cache block must not change the
# simulation: host memory has no blocks, so only the device side may split a
# host copy. Run one HAL workload against the daemon with every host copy
# buffer on a 64-byte block, then 48 bytes past one, where a 37-byte copy
# crosses a block. Then require the same end time and identical statistics.

DAEMON_EXEC=${1:?Daemon executable (lv) not provided}
DAEMON_LUA=${2:?Daemon lua script (daemon.lua) not provided}
TEST_EXEC=${3:?Test executable not provided}

# Socket paths must stay short, so keep the work directory under TMPDIR.
WORK=$(mktemp -d "${TMPDIR:-/tmp}/formosa-offset.XXXXXX")
DAEMON_PID=
cleanup() {
  if [ -n "${DAEMON_PID}" ]; then
    kill "${DAEMON_PID}" 2>/dev/null || true
    wait "${DAEMON_PID}" 2>/dev/null || true
  fi
  rm -rf "${WORK}"
}
trap cleanup EXIT

run() {
  local dir=$1 offset=$2
  mkdir -p "${dir}"
  export AGENT_SOCKET_PATH="${dir}/agent.sock"
  # The test reaches this daemon over lv, whatever backend the caller names.
  export FORMOSA_REAL=lv
  (cd "${dir}" && exec "${DAEMON_EXEC}" "${DAEMON_LUA}" --stats "${dir}/stats.toml") \
    >"${dir}/daemon.log" 2>&1 &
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
  FORMOSA_HAL_TEST_HOST_OFFSET="${offset}" "${TEST_EXEC}"
  # HAL cleanup sends Terminate; the daemon then ends the simulation and writes
  # its statistics.
  wait "${DAEMON_PID}"
  DAEMON_PID=
  if [ ! -s "${dir}/stats.toml" ]; then
    cat "${dir}/daemon.log"
    echo "Error: the daemon wrote no statistics"
    exit 1
  fi
}

run "${WORK}/aligned" 0
run "${WORK}/offset" 48

# Event counters alone miss a uniform delay, so compare when each run ended.
stop_time() {
  sed -n 's/.*\[ *\([0-9]*\) ns\].*Simulation stops.*/\1/p' "$1/daemon.log" | tail -n 1
}
ALIGNED_END=$(stop_time "${WORK}/aligned")
OFFSET_END=$(stop_time "${WORK}/offset")
if [ -z "${OFFSET_END}" ] || [ "${OFFSET_END}" != "${ALIGNED_END}" ]; then
  echo "Error: simulation ended at ${OFFSET_END:-?} ns with offset host buffers," \
    "${ALIGNED_END:-?} ns with aligned ones"
  exit 1
fi
if ! cmp -s "${WORK}/aligned/stats.toml" "${WORK}/offset/stats.toml"; then
  diff -u "${WORK}/aligned/stats.toml" "${WORK}/offset/stats.toml" || true
  echo "Error: offset host buffers changed the simulation statistics"
  exit 1
fi
echo "Offset host buffers kept the statistics and the end time (${ALIGNED_END} ns) identical"

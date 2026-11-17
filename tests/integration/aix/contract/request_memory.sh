#!/usr/bin/bash
# Copyright (c) 2026 Raman Dzehtsiar
# SPDX-License-Identifier: MIT
#
# Purpose:
#   Exercise the live request-memory limit while many reads are waiting for
#   a deliberately paused daemon. Keep admission failures local to callers.
#
# Usage:
#   Run through `make test` in the AIX CMake binary directory.
#   Directly on a testing AIX deployment:
#     bash tests/integration/aix/contract/request_memory.sh

set -u

. "${USFS_SOURCE_DIR:?}/tests/helpers/aix.sh"

BASE=/tmp/usfs-request-memory.$$
MOUNT=$BASE/mnt
SCENARIO=$BASE/scenario
REQUESTS=$BASE/requests.log
BARRIERS=$BASE/barriers
WORKER_COUNT=40
DAEMON_PID=0
WORKER_PIDS=

memory_field()
{
    printf '%s\n' "$1" | awk -F= -v name="$2" '$1 == name { sub(/[[:space:]].*$/, "", $2); print $2; exit }'
}

is_mounted()
{
    mount 2>/dev/null | grep -q " $MOUNT "
}

all_workers_ready()
{
    ready_count=$(find "$BASE" -name 'ready.*' -print | wc -l)
    [ "$ready_count" -eq "$WORKER_COUNT" ]
}

all_workers_done()
{
    done_count=$(find "$BASE" -name 'done.*' -print | wc -l)
    [ "$done_count" -eq "$WORKER_COUNT" ]
}

memory_drained()
{
    memory_state=$(/usr/sbin/usfsctl memory status 2>/dev/null) || return 1
    [ "$(memory_field "$memory_state" current_bytes)" -eq 0 ]
}

cleanup()
{
    : >"$BARRIERS/after-read.release" 2>/dev/null || true
    : >"$BASE/go" 2>/dev/null || true
    for worker_pid in $WORKER_PIDS; do
        kill -TERM "$worker_pid" 2>/dev/null || true
    done
    if is_mounted; then
        umount "$MOUNT" >/dev/null 2>&1 || umount -f "$MOUNT" >/dev/null 2>&1 || true
    fi
    if [ "$DAEMON_PID" -ne 0 ]; then
        kill -TERM "$DAEMON_PID" 2>/dev/null || true
        wait "$DAEMON_PID" 2>/dev/null || true
    fi
    /usr/sbin/usfsctl memory set unlimited >/dev/null 2>&1 || true
    if ! is_mounted; then
        rm -rf "$BASE"
    fi
}

trap cleanup 0
trap 'exit 1' 1 2 15

mkdir -p "$MOUNT" "$BARRIERS"
tap_plan 8

initial_state=$(/usr/sbin/usfsctl memory status)
minimum_limit=$(memory_field "$initial_state" minimum_limit_bytes)
initial_rejections=$(memory_field "$initial_state" ordinary_rejections)
if [ "$(memory_field "$initial_state" limit)" = unlimited ] && [ "$minimum_limit" -gt 0 ]; then
    tap_ok 0 "fresh implementation starts unlimited and advertises a finite minimum"
else
    tap_ok 1 "fresh implementation starts unlimited and advertises a finite minimum"
fi

if /usr/sbin/usfsctl memory set 1 >/dev/null 2>&1; then
    tap_ok 1 "limits below the protected reserve are rejected"
else
    tap_ok 0 "limits below the protected reserve are rejected"
fi

/usr/sbin/usfsctl memory set "$minimum_limit" >/dev/null
limited_state=$(/usr/sbin/usfsctl memory status)
tap_is "$(memory_field "$limited_state" limit)" "$minimum_limit" \
    "a finite limit takes effect without reloading the extension"

printf 'USFS-SCENARIO 1\nREAD hold 30000 1\n' >"$SCENARIO"
USFS_SCENARIO_FULL_READS=1 \
USFS_SCENARIO_FILE_SIZE=65536 \
USFS_SCENARIO_BARRIER_DIR="$BARRIERS" \
    /usr/sbin/usfs_scenario_daemon "$MOUNT" "$SCENARIO" "$REQUESTS" \
    >"$BASE/daemon.log" 2>&1 &
DAEMON_PID=$!
usfs_wait_until "request-memory mount" 30 is_mounted || exit 1

worker_index=0
while [ "$worker_index" -lt "$WORKER_COUNT" ]; do
    (
        /usr/sbin/usfs_io_probe read-held "$MOUNT/file" \
            "$BASE/ready.$worker_index" "$BASE/go" \
            >"$BASE/worker.$worker_index.out" 2>"$BASE/worker.$worker_index.err"
        printf '%s\n' "$?" >"$BASE/worker.$worker_index.rc"
        : >"$BASE/done.$worker_index"
    ) &
    WORKER_PIDS="$WORKER_PIDS $!"
    worker_index=$((worker_index + 1))
done

usfs_wait_until "all read handles" 30 all_workers_ready || exit 1
: >"$BASE/go"
usfs_wait_until "held daemon read" 15 test -f "$BARRIERS/after-read.ready" || exit 1
sleep 2
held_state=$(/usr/sbin/usfsctl memory status)
held_rejections=$(memory_field "$held_state" ordinary_rejections)
held_current=$(memory_field "$held_state" current_bytes)
if [ "$held_rejections" -gt "$initial_rejections" ] &&
   [ "$held_current" -gt 0 ] && [ "$held_current" -le "$minimum_limit" ]; then
    tap_ok 0 "parallel reads trigger budget rejection before the limit is exceeded"
else
    tap_diag "current=$held_current limit=$minimum_limit rejections=$held_rejections initial=$initial_rejections"
    tap_ok 1 "parallel reads trigger budget rejection before the limit is exceeded"
fi

: >"$BARRIERS/after-read.release"
usfs_wait_until "all request-memory readers" 35 all_workers_done || exit 1
for worker_pid in $WORKER_PIDS; do wait "$worker_pid" 2>/dev/null || true; done
# close may return EAGAIN from its ordinary FLUSH while the shared pool is full.
# The probe accepts only that close error and reports read(2) separately.
eagain_count=0
successful_count=0
unexpected_count=0
unexpected_sample=
worker_index=0
while [ "$worker_index" -lt "$WORKER_COUNT" ]; do
    worker_exit=$(cat "$BASE/worker.$worker_index.rc")
    worker_output=$(cat "$BASE/worker.$worker_index.out")
    if [ "$worker_exit" -ne 0 ]; then
        unexpected_count=$((unexpected_count + 1))
    elif printf '%s\n' "$worker_output" | grep -q '^result=-1 errno=[0-9][0-9]* eagain=1$'; then
        eagain_count=$((eagain_count + 1))
    elif printf '%s\n' "$worker_output" | grep -q '^result=65536 errno=[0-9][0-9]* eagain=0$'; then
        successful_count=$((successful_count + 1))
    else
        unexpected_count=$((unexpected_count + 1))
    fi
    if [ "$unexpected_count" -gt 0 ] && [ -z "$unexpected_sample" ]; then
        unexpected_sample="worker=$worker_index exit=$worker_exit output=$worker_output"
    fi
    worker_index=$((worker_index + 1))
done
if [ "$unexpected_count" -gt 0 ]; then
    tap_diag "first unexpected reader: $unexpected_sample"
fi
if [ "$eagain_count" -gt 0 ] && [ "$unexpected_count" -eq 0 ]; then
    tap_ok 0 "rejected readers receive EAGAIN"
else
    tap_diag "eagain=$eagain_count successful=$successful_count unexpected=$unexpected_count"
    tap_ok 1 "rejected readers receive EAGAIN"
fi
if [ "$successful_count" -gt 0 ] && [ "$unexpected_count" -eq 0 ]; then
    tap_ok 0 "admitted readers complete after the daemon barrier releases"
else
    tap_diag "eagain=$eagain_count successful=$successful_count unexpected=$unexpected_count"
    tap_ok 1 "admitted readers complete after the daemon barrier releases"
fi
usfs_wait_until "request memory drain" 10 memory_drained
tap_ok "$?" "all admitted reservations are released after the daemon responds"

/usr/sbin/usfsctl memory set 0 >/dev/null
unlimited_state=$(/usr/sbin/usfsctl memory status)
tap_is "$(memory_field "$unlimited_state" limit)" unlimited \
    "zero disables the limit immediately"

tap_finish

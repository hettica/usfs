#!/usr/bin/env bash
# Copyright (c) 2026 Raman Dzehtsiar
# SPDX-License-Identifier: MIT
#
# Purpose:
#   Build and qualify the production-RPM real-AIX soak archive, including its
#   inventory, checksums, bounded smoke, failure capture, and isolated journeys.
#
# Usage:
#   From an AIX checkout as root:
#     bash tests/package/soak_archive.sh

set -u
ROOT=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
BUILD_ROOT=${USFS_SOAK_TEST_BUILD:-$ROOT/build/soak-qualification}
# Campaign data needs substantially more space than the small AIX /var
# filesystem commonly provides. /home is also the documented operator
# workspace; callers can select another filesystem with sufficient free space.
WORK_ROOT=${USFS_SOAK_TEST_WORKDIR:-/home/usfs-soak-runs}
mkdir -p "$BUILD_ROOT" "$WORK_ROOT" || exit 1
# Each invocation owns its build, extraction and results.
run_id="$(date +%Y%m%d-%H%M%S)-$$"
BUILD_ROOT="$BUILD_ROOT/run-$run_id"
WORK_ROOT="$WORK_ROOT/qualification-$run_id"
mkdir -m 755 "$BUILD_ROOT" "$WORK_ROOT" || exit 1
EXTRACT="$WORK_ROOT/archive"
mkdir -p "$EXTRACT" || exit 1
chmod 755 "$WORK_ROOT" "$EXTRACT" || exit 1
FAILED=0
NUMBER=0

report()
{
    description=$1
    shift
    NUMBER=$((NUMBER + 1))
    if "$@"; then
        echo "ok $NUMBER - $description"
    else
        echo "not ok $NUMBER - $description"
        FAILED=1
    fi
    return "$?"
}

trap 'exit 1' HUP INT TERM

echo "TAP version 13"
echo "1..8"

cmake -S "$ROOT" -B "$BUILD_ROOT" >/dev/null || exit 1
cmake --build "$BUILD_ROOT" --target soak >/dev/null || exit 1
shopt -s nullglob
archives=("$BUILD_ROOT"/packages/usfs-soak-*.tar.gz)
[[ ${#archives[@]} -eq 1 ]] || exit 1
LOCAL_ARCHIVE=${archives[0]}
NAME=$(basename "$LOCAL_ARCHIVE" .tar.gz)

report "archive has the exact release inventory" bash -c '
  entries=$(gzip -dc "$1" | tar -tf -)
  for path in script.sh lifecycle.sh nested-mount.sh manifest.txt CHECKSUMS.sha256 \
    bin/usfs_mirror bin/usfs_memfs bin/usfs_scenario_daemon \
    bin/usfs_io_probe bin/usfsctl bin/usfs_soak_worker \
    bin/usfs_admin_probe bin/record_lock_probe bin/mapped_sharing_probe bin/shmat_growth_probe \
    conf/defaults.conf lib/common.ksh; do
      grep -qx "$2/$path" <<<"$entries" || exit 1
  done
' _ "$LOCAL_ARCHIVE" "$NAME"

report "archive excludes testing kernel and private control tools" bash -c '
  ! gzip -dc "$1" | tar -tf - | grep -Eq "usfs[.]kext|usfs_testctl|usfs_usercopy_test|usfs_coverage"
' _ "$LOCAL_ARCHIVE"

report "archive paths are relative and cannot escape extraction" bash -c '
  ! gzip -dc "$1" | tar -tf - | grep -Eq "^/|(^|/)[.][.](/|$)"
' _ "$LOCAL_ARCHIVE"

set -o pipefail
gzip -dc "$LOCAL_ARCHIVE" | (cd "$EXTRACT" && tar -xf -) || exit 1
cd "$EXTRACT/$NAME" || exit 1
. ./manifest.txt
verify_payload()
{
    while read -r expected file; do
        digest=$(perl bin/sha256.pl "$file") || return 1
        [[ ${digest%% *} == "$expected" ]] || return 1
    done <CHECKSUMS.sha256
}

install_candidate()
{
    if rpm -q usfs >/dev/null 2>&1; then
        rpm -e usfs || return 1
    fi
    rpm -ivh "$RPM_FILE" && rpm -Vp "$RPM_FILE" &&
        [[ $(rpm -q usfs) == "$RPM_QUERY" ]]
}

smoke()
{
    export USFS_SOAK_WORKDIR="$WORK_ROOT/smoke"
    ./script.sh --check 1 && ./script.sh 1 || return 1
    local logs=("$USFS_SOAK_WORKDIR"/run-*/events.log)
    [[ ${#logs[@]} -eq 1 ]] || return 1
    grep -q 'RELEASE_IO_PASSED' "${logs[0]}" &&
        grep -q 'MAPPED_SHARING_PASSED' "${logs[0]}" &&
        grep -q 'DAEMON_RESTART id=memfs1 style=graceful' "${logs[0]}" &&
        grep -q 'DAEMON_RESTART id=memfs2 style=abrupt' "${logs[0]}" &&
        grep -q ' COMPLETE$' "${logs[0]}"
}

check_failure()
{
    export USFS_SOAK_WORKDIR="$WORK_ROOT/injection"
    USFS_SOAK_SECONDS=60 USFS_SOAK_INJECT_WORKER_FAILURE=2 ./script.sh 1
    [[ $? -eq 1 ]] || return 1
    local runs=("$USFS_SOAK_WORKDIR"/run-*)
    [[ ${#runs[@]} -eq 1 ]] || return 1
    local run=${runs[0]}
    grep -q '^state=failed$' "$run/state/workers/worker1.status" &&
        [[ -s "$run/failure-summary.txt" && -s "$run/diagnostics/usfs.trc" &&
           -s "$run/diagnostics/usfs.trc.txt" ]] && ! mount | grep -F "$run"
}

report "every archive payload checksum verifies" verify_payload
[[ $FAILED -eq 0 ]] || exit 1
report "fresh production RPM matches the archive" install_candidate
[[ $FAILED -eq 0 ]] || exit 1
export USFS_SOAK_WORKERS=2 USFS_SOAK_TEST_UNDERSIZED=1
USFS_SOAK_SECONDS=${SOAK_SMOKE_SECONDS:-600} USFS_SOAK_RESTART_SECONDS=${SOAK_SMOKE_RESTART_SECONDS:-120} \
    report "bounded campaign verifies release probes and both restart styles" smoke
report "injected worker failure returns failure and captures diagnostics" check_failure
report "nested and isolated lifecycle journeys pass" bash -c './nested-mount.sh 1 && ./lifecycle.sh 1'
echo "# qualification evidence: $WORK_ROOT"
[[ "$FAILED" -eq 0 ]]

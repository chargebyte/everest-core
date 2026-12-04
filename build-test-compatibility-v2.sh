#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

set -uo pipefail

repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd) || exit 1
cd -- "$repo_dir" || exit 1

build_dir=${BUILD_DIR:-build-native}
jobs=${JOBS:-4}
log_file=$(mktemp /tmp/everest-compatibility-v2-XXXXXX.log) || exit 1
printf 'Logdatei: %s\n' "$log_file"

(
  set -e

  date --iso-8601=seconds
  git branch --show-current
  git rev-parse HEAD
  git status --short
  cmake --version
  c++ --version

  cmake -S . -B "$build_dir" \
    -DBUILD_TESTING=ON \
    -DEVEREST_TEST_PACKAGES='base;iso15118;core;runtime'

  cmake --build "$build_dir" --parallel "$jobs" --target \
    EvseManager \
    Evse15118D20 \
    EvseManagerSimulator \
    everest-core_EvseManager_tests \
    everest-framework_tests \
    everest-core_API_serialize_tests \
    test_fsm_dc_charge_parameter_discovery \
    test_fsm_schedule_exchange_dc

  test_filter='everest-core_EvseManager_tests|everest-core_API_serialize_tests|[Dd][Cc] charge parameter discovery|DC schedule exchange|Command-specific timeout|Command results work with both|Cmd result arriving after'

  ctest --test-dir "$build_dir" -N -R "$test_filter"

  ctest --test-dir "$build_dir" \
    --verbose \
    --output-on-failure \
    --no-tests=error \
    -R "$test_filter"
) 2>&1 | tee "$log_file"

result=${PIPESTATUS[0]}
printf '\nExit-Code: %s\nLogdatei: %s\n' "$result" "$log_file" | tee -a "$log_file"
exit "$result"

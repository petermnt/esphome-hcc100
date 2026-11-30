#!/bin/sh
# Usage: sh tests/run_auth_tests.sh <ArduinoJson src directory> [extra C++/linker flags]
set -eu

json_include=${1:?pass the ArduinoJson 7.4.3 src directory}
shift
test_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
src="$test_dir/../hcc100_components/hcc100"
build_dir=$(mktemp -d)
trap 'rm -rf "$build_dir"' EXIT

"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
  -I"$json_include" -I"$src" "$test_dir/auth_peer_driver.cpp" \
  "$src/framing.cpp" "$src/auth_session.cpp" "$src/auth_crypto.cpp" "$src/polling.cpp" \
  "$@" -lmbedx509 -lmbedcrypto -o "$build_dir/auth-peer"

HCC100_AUTH_DRIVER="$build_dir/auth-peer" "${PYTHON:-python3}" -m pytest -q \
  "$test_dir/test_auth_peer.py" "$test_dir/test_poll_peer.py"

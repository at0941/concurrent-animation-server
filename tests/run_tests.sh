#!/usr/bin/env bash

set -eu

echo ""
echo "Running common helper tests..."
./tests/common_test

echo ""
echo "Running server connection, response and RPC tests..."
./tests/server_test

echo ""
echo "All tests passed."

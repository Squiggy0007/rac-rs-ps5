#!/bin/bash
# Runs a build step and, if it fails, shows the end of its output as the run's error. SPDX-License-Identifier: GPL-3.0-or-later
set -o pipefail; log="$(mktemp)"
"$@" 2>&1 | tee "$log" && exit 0
# a server that did not answer: once more
if grep -qE "returned error: 5[0-9][0-9]|Could not resolve host|Connection (timed out|reset)|RPC failed|download.*failed" "$log"; then sleep 60; "$@" 2>&1 | tee "$log" && exit 0; fi
{ grep -nE "error:|Error|FAILED|undefined symbol|No such file" "$log" | cut -c1-300 | tail -25; echo ----; tail -25 "$log" | cut -c1-400; for f in work/PS5_Vulkan/.deps/work/*.log; do [ -f "$f" ] && { echo "== $f"; tail -8 "$f" | cut -c1-300; }; done; } > "$log.t"
echo "::error::$(sed 's/%/%25/g' "$log.t" | tr '\r' ' ' | awk '{printf "%s%%0A", $0}')"; exit 1

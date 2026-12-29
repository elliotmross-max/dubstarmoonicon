#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build
echo "compiling..."
${CC:-cc} -O2 -Wall -Wextra -DDSM_HOST_SIM -I src -o build/host_sim \
    src/host_sim.c src/suborg.c src/schwung_dubstarmoonicon.c -lm
echo "compiled clean. running:"; echo
./build/host_sim
if command -v python3 >/dev/null; then
    ${CC:-cc} -std=gnu11 -O2 -Wall -Wextra -I src -o build/print_chain_params tests/print_chain_params.c
    python3 tests/check_remote_ui.py build/print_chain_params remote-ui-schema.json
fi

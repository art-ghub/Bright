#!/bin/sh
# Build the compiler first: see README.md in the root folder. BRIGHT names another one.
cd "$(dirname "$0")" && "${BRIGHT:-../../build/bright}" glim.bri "$@"

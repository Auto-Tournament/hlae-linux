#!/usr/bin/env bash
# Builds liboacam.so in the Steam Runtime (sniper) SDK, so it loads inside CS2's runtime.
set -euo pipefail
cd "$(dirname "$0")"
docker run --rm -v "$PWD:/w" -w /w registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest \
  gcc -std=c11 -O2 -Wall -Wextra -fPIC -shared -o liboacam.so oacam.c capture.c -lpthread -lm -ldl
# Ship it as a new file renamed into place: overwriting the loaded .so crashes the running CS2.

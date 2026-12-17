#!/usr/bin/env bash
# Builds the arena's image here (the C++ tests run during the build), loads it on the host and
# restarts the arena there:
#
#   apps/arena/deploy/ship.sh user@host
#
# ARENA_DOCKER_BUILD replaces "docker build", to add a cache or build arguments
# (.github/workflows/deploy-arena.yml).
#
# The host needs docker with compose, the user in the docker group, and /srv/arena, /etc/arena set up
# (README.md here). Nothing else on the host changes: no firewall rule, no other service.

set -euo pipefail

host=${1:?usage: ship.sh user@host}
read -ra docker_build <<< "${ARENA_DOCKER_BUILD:-docker build}"
cd "$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"

# The files git knows of, committed or not; never the ignored ones (build directories, node_modules)
git ls-files -z -co --exclude-standard | tar --null -T - -c \
  | "${docker_build[@]}" -t arena:latest -f apps/arena/deploy/Dockerfile -

docker save arena:latest | gzip -1 | ssh "$host" docker load
scp apps/arena/deploy/compose.yaml "$host:/srv/arena/compose.yaml"

# --wait: until it runs (it applies arena.sql and connects to the database first)
ssh "$host" docker compose -f /srv/arena/compose.yaml up -d --wait
ssh "$host" docker image prune -f

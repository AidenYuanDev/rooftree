# What CI's jobs run in (.github/workflows/ci.yml builds it, with .github as the context, and keeps it
# in ghcr.io)
FROM ubuntu:26.04
COPY scripts/install-deps.sh /tmp/install-deps.sh
RUN /tmp/install-deps.sh && rm /tmp/install-deps.sh

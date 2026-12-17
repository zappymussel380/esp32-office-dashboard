#!/bin/bash
# Run on tortuga: copy aggregator from compass (CT106) to spyglass (CT109), install deps, restart.
set -euo pipefail
SRC_CT=106; DST_CT=109
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pct exec $SRC_CT -- tar -C /root/dash/aggregator -czf /tmp/agg.tgz --exclude=.venv --exclude=__pycache__ --exclude=.pytest_cache dash_agg requirements.txt deploy
pct pull $SRC_CT /tmp/agg.tgz "$tmp/agg.tgz"; pct exec $SRC_CT -- rm -f /tmp/agg.tgz
pct push $DST_CT "$tmp/agg.tgz" /tmp/agg.tgz
pct exec $DST_CT -- bash -euc '
  mkdir -p /opt/dash/app && rm -rf /opt/dash/app/dash_agg && tar -C /opt/dash/app -xzf /tmp/agg.tgz && rm /tmp/agg.tgz
  [ -x /opt/dash/venv/bin/pip ] || python3 -m venv /opt/dash/venv
  /opt/dash/venv/bin/pip install -q --disable-pip-version-check -r /opt/dash/app/requirements.txt
  install -m 644 /opt/dash/app/deploy/dash-aggregator.service /etc/systemd/system/dash-aggregator.service
  systemctl daemon-reload && systemctl enable -q dash-aggregator && systemctl restart dash-aggregator
  sleep 2; systemctl is-active dash-aggregator; curl -fsS http://127.0.0.1:8080/healthz; echo'

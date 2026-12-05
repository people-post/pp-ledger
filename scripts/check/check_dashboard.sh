#!/usr/bin/env bash
# deploy/monitoring/grafana-dashboard.json is what deploy/monitoring/gen_grafana_dashboard.py makes, and every
# pp_ledger_* series the generator queries is in docs/contracts/NODE_METRICS.md (a series renamed or dropped there
# would leave a panel empty). Usage: scripts/check/check_dashboard.sh [--fix]  (--fix: regenerate the JSON)
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
gen="${root}/deploy/monitoring/gen_grafana_dashboard.py"
json="${root}/deploy/monitoring/grafana-dashboard.json"
contract="${root}/docs/contracts/NODE_METRICS.md"

if [[ "${1:-}" == --fix ]]; then
  python3 "${gen}" >"${json}"
  echo "wrote ${json#"${root}/"}"
fi
if ! diff -u "${json}" <(python3 "${gen}"); then
  echo "deploy/monitoring/grafana-dashboard.json is not the generator's output: scripts/check/check_dashboard.sh --fix" >&2
  exit 1
fi
missing=0
while read -r series; do
  base="${series%_sum}"
  base="${base%_count}"
  if ! grep -q "\`${base}\`" "${contract}"; then
    echo "the dashboard queries ${series}, which NODE_METRICS.md does not list" >&2
    missing=1
  fi
done < <(grep -o 'pp_ledger_[a-z_]*' "${gen}" | sort -u)
[[ "${missing}" == 0 ]] || exit 1
echo "OK: the dashboard is the generator's output, and every series it queries is in NODE_METRICS.md"

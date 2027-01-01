#!/usr/bin/env bash
# L-SMOKE-CLOCK (pp-specs outside-time OT002): a node's clock is its own, corrected by what its upstream says by at
# most 15 s. One network, the beacon's clock true, the others' wall clocks shifted with libfaketime:
#   miner2, 10 s ahead: within the bound, corrected; it seals blocks as miner1 does;
#   miner3, 20 s ahead: past it; its HEALTH says why and it seals nothing while the others seal;
#   relay2, 20 s behind, following the beacon: past it; its HEALTH says why and it answers no time, so relay3,
#   following relay2, starts on its own clock and logs why; relay2 still follows the chain.
#
# Usage (libfaketime: `apt install libfaketime`, or PP_LEDGER_SMOKE_FAKETIME_LIB=<path to libfaketime.so.1>):
#   ./scripts/test/pp_ledger_clock_smoke.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
export PP_LEDGER_SMOKE_CLOCK_SHIFTS="miner2=+10 miner3=+20 relay2=-20"
export PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS="${PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS:-1000}"
# shellcheck source=pp_ledger_smoke_lib.sh
source "${ROOT}/scripts/test/pp_ledger_smoke_lib.sh"

[[ -f "$FAKETIME_LIB" ]] || die "libfaketime not at ${FAKETIME_LIB}: apt install libfaketime, or set PP_LEDGER_SMOKE_FAKETIME_LIB"
readonly PAST="past the 15000 ms an upstream may correct"
readonly LOAD_SECONDS=60

produced() { # miner index: blocks it sealed
  grep -ac 'Block produced successfully' "${TEST_DIR}/miner$1/console.log" || true
}
not_ready() { # node multiaddr: why it is not ready ("" when ready, "(no answer)" when HEALTH is not answered)
  local out
  out=$(timeout 10 "$BUILD_DIR/app/pp-client" -b --host "$1" health 2>/dev/null) || {
    echo "(no answer)"
    return 0
  }
  python3 -c 'import json,sys; v=json.load(sys.stdin).get("notReady"); print("" if v is None else v)' <<<"$out" 2>/dev/null ||
    echo "(no answer)"
}
says_past() { # node multiaddr, its name: wait (90 s: past one re-check) until its HEALTH says its clock is past the bound
  local why deadline=$((SECONDS + 90))
  until why=$(not_ready "$1") && [[ "$why" == *"$PAST"* ]]; do
    ((SECONDS < deadline)) || die "$2 does not say its clock is past the bound: '${why}'"
    sleep 1
  done
  echo -e "${GREEN}  ✓ $2 says why: ${why}${NC}"
}
ready_within() { # node multiaddr, its name: wait (60 s) until it is ready
  local why deadline=$((SECONDS + 60))
  until why=$(not_ready "$1") && [[ -z "$why" ]]; do
    [[ "$why" != *"$PAST"* ]] || die "$2 says its clock is past the bound: ${why}"
    ((SECONDS < deadline)) || die "$2 not ready: '${why}'"
    sleep 1
  done
  echo -e "${GREEN}  ✓ $2 is ready${NC}"
}

stop_network || true
network_up
wait_for_beacon_rpc 60
start_relay relay2 "$RELAY2_PORT"

echo -e "${BLUE}═══ Each node's clock against the bound ═══${NC}"
says_past "$(miner_multiaddr 3)" "miner3 (20 s ahead)"
says_past "$(cat "${MULTIADDR_DIR}/relay2")" "relay2 (20 s behind)"
ready_within "$(miner_multiaddr 1)" "miner1 (clock true)"
ready_within "$(miner_multiaddr 2)" "miner2 (10 s ahead, within the bound)"
start_relay relay3 "$RELAY3_PORT" "$(cat "${MULTIADDR_DIR}/relay2")"
deadline=$((SECONDS + 30))
until grep -aq "Time calibration skipped: .*No time from this node: this host's clock is" \
  "${TEST_DIR}/relay3/console.log"; do
  ((SECONDS < deadline)) || die "relay3 did not log that relay2 answered no time"
  sleep 1
done
echo -e "${GREEN}  ✓ relay2 answers no time: relay3 starts on its own clock and says why${NC}"

echo -e "${BLUE}═══ Transfers for ${LOAD_SECONDS} s: who seals ═══${NC}"
accounts="${TEST_DIR}/clock-accounts.json"
load_accounts "$accounts" 20
declare -A before
for miner in 1 2 3; do
  before[$miner]=$(produced "$miner")
done
timeout $((LOAD_SECONDS + 120)) "$BUILD_DIR/app/pp-client" -b --host "$(relay_multiaddr)" load --accounts "$accounts" \
  --mix tx_add -r 4 -d "$LOAD_SECONDS" --peers 4 --drain 30 --json "${TEST_DIR}/clock-load.json" \
  >"${TEST_DIR}/clock-load.log" 2>&1 || die "load failed: $(tail -3 "${TEST_DIR}/clock-load.log")"
for miner in 1 2 3; do
  sealed[$miner]=$(($(produced "$miner") - before[$miner]))
  echo -e "${CYAN}  miner${miner} sealed ${sealed[$miner]} block(s)${NC}"
done
((sealed[1] > 0)) || die "miner1 (clock true) sealed nothing"
((sealed[2] > 0)) || die "miner2 (10 s ahead, within the bound) sealed nothing"
((sealed[3] == 0)) || die "miner3 (past the bound) sealed ${sealed[3]} block(s)"
echo -e "${GREEN}  ✓ within the bound a miner seals; past it, none${NC}"

tip=$(get_next_block_id)
relay2_next=$(health_field "$(cat "${MULTIADDR_DIR}/relay2")" nextBlockId)
[[ -n "$relay2_next" ]] && ((relay2_next + 3 >= tip)) || die "relay2 stopped following (${relay2_next:-?} of ${tip})"
echo -e "${GREEN}  ✓ relay2 follows the chain (block ${relay2_next} of ${tip})${NC}"

stop_network
echo -e "${GREEN}✓ L-SMOKE-CLOCK passed${NC}"

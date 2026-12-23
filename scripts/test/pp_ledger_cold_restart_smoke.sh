#!/usr/bin/env bash
# L-SMOKE-COLD-RESTART: the whole network goes dark at once and comes back on its own.
#   blackout     every node killed at once (SIGKILL: no clean stop, as a host losing its power or a
#                fleet restarted together), then started again in the worst order: the miners first,
#                the relay, and the beacon last, BEACON_LATE seconds later, inside the startup window
#                (NetworkTuning::startupSyncTimeout, 5 min). Nobody steps in: the relay and the miners
#                wait for their upstream, every node keeps the history it held, the chain grows again,
#                every miner registers again and transfers are taken and included.
#   past window  the same, the beacon back only after the startup window: the relay and the miners give
#                up and exit (no node waits forever on a dead upstream), and once they are started again,
#                as a supervisor does (deploy/compose.yml: restart: unless-stopped), the network is back.
#                PP_LEDGER_COLD_RESTART_PAST_WINDOW=0 skips it (it waits out the 5-minute window).
#
# Usage:
#   ./scripts/test/pp_ledger_cold_restart_smoke.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
export PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS="${PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS:-1000}"
# shellcheck source=pp_ledger_smoke_lib.sh
source "${ROOT}/scripts/test/pp_ledger_smoke_lib.sh"

readonly BEACON_LATE="${PP_LEDGER_COLD_RESTART_BEACON_LATE:-60}" # seconds the beacon comes back after the rest
readonly STARTUP_WINDOW=300                                       # NetworkTuning::kDefaultStartupSyncTimeout
readonly PAST_WINDOW="${PP_LEDGER_COLD_RESTART_PAST_WINDOW:-1}"

client="$BUILD_DIR/app/pp-client"
accounts="${TEST_DIR}/load-accounts.json"

# followers: the relay and every miner, by their names in the PID file.
followers() {
  echo relay
  local n
  for n in $(seq 1 "$NUM_MINERS"); do
    echo "miner${n}"
  done
}

# node_multiaddr <name>: the multiaddr node <name> listens on.
node_multiaddr() {
  case "$1" in
  beacon) beacon_multiaddr ;;
  relay) relay_multiaddr ;;
  miner*) miner_multiaddr "${1#miner}" ;;
  esac
}

# block_hash <name> <id>: the hash node <name> holds for block <id> (empty when it holds none).
block_hash() {
  timeout 10 "$client" -b --host "$(node_multiaddr "$1")" block "$2" 2>/dev/null |
    python3 -c 'import json, sys; print(json.load(sys.stdin)["hash"])' 2>/dev/null || echo ""
}

# blackout: every node killed at once, no clean stop.
blackout() {
  local name pid
  while IFS=: read -r name pid; do
    kill -9 "$pid" 2>/dev/null || true
  done <"$PID_FILE"
  while IFS=: read -r name pid; do
    while kill -0 "$pid" 2>/dev/null; do sleep 0.1; done
  done <"$PID_FILE"
  rm -f "$PID_FILE"
  echo -e "${CYAN}  every node killed at once (SIGKILL)${NC}"
}

# launch_followers: the miners, then the relay, started without waiting for them (their upstream is
# down: they are not ready until it is back).
launch_followers() {
  local n
  for n in $(seq 1 "$NUM_MINERS"); do
    launch_miner "$n"
  done
  create_relay_config relay "$RELAY_PORT" "" ""
  run_bg_cmd "${TEST_DIR}/relay/console.log" "$(node_bin relay pp-relay)" -d "${TEST_DIR}/relay" ${DEBUG_FLAG}
  save_pid relay $!
}

# await_followers <seconds>: every follower ready (its run loop serving) within <seconds>.
await_followers() {
  local name
  for name in $(followers); do
    wait_until_ready "$name" "${TEST_DIR}/${name}/console.log" "$1" || die "${name} did not come back"
  done
}

# history_kept <id> <hash>: every node holds block <id> with the hash it had before the blackout.
history_kept() {
  local id=$1 want=$2 name got
  for name in beacon $(followers); do
    got=$(block_hash "$name" "$id")
    [[ "$got" == "$want" ]] || die "${name} holds block ${id} as '${got:-none}', not '${want}'"
  done
  echo -e "${GREEN}  ✓ every node kept its history: block ${id} the same on all of them${NC}"
}

# back <name> <tip before> <seconds since the beacon started>: the chain grows past the tip before,
# every node follows it, every miner is registered again, and transfers are taken and included.
back() {
  local name=$1 tip0=$2 started=$3 i next peers lag
  for i in $(seq 1 120); do
    next=$(health_field "$(beacon_multiaddr)" nextBlockId)
    ((${next:-0} > tip0)) && break
    sleep 1
  done
  ((${next:-0} > tip0)) || die "${name}: the chain did not grow past block ${tip0} (${next:-?})"
  echo -e "${GREEN}  ✓ ${name}: the chain grows again (block ${next}, $((SECONDS - started)) s after the beacon started)${NC}"
  for i in $(seq 1 90); do
    peers=$(health_field "$(relay_multiaddr)" minerPeers)
    ((${peers:-0} >= NUM_MINERS)) && break
    sleep 1
  done
  ((${peers:-0} >= NUM_MINERS)) || die "${name}: only ${peers:-0} of ${NUM_MINERS} miners registered again"
  echo -e "${GREEN}  ✓ ${name}: every miner registered again through the relay${NC}"
  local report="${TEST_DIR}/cold-restart-${name}.json"
  timeout 300 "$client" -b --host "$(relay_multiaddr)" load --accounts "$accounts" --mix tx_add -r 10 -d 10 \
    --drain 60 --json "$report" >"${report%.json}.log" 2>&1 || die "load (${name}) failed: $(tail -3 "${report%.json}.log")"
  load_check "$report" "r['taken'] == r['validSent'] == r['included']" \
    "${name}: transfers taken and included ($((SECONDS - started)) s after the beacon started)"
  local tip name2
  tip=$(health_field "$(beacon_multiaddr)" nextBlockId)
  for name2 in $(followers); do
    for i in $(seq 1 30); do
      next=$(health_field "$(node_multiaddr "$name2")" nextBlockId)
      lag=$((tip - ${next:-0}))
      ((lag <= 3)) && break
      sleep 1
    done
    ((lag <= 3)) || die "${name}: ${name2} is behind: block ${next:-?} of ${tip}"
  done
  echo -e "${GREEN}  ✓ ${name}: every node within 3 blocks of the beacon (${tip})${NC}"
}

# before <name>: the tip the beacon holds and the hash of the block under it, as "<tip> <id> <hash>".
before() {
  local tip id hash
  tip=$(health_field "$(beacon_multiaddr)" nextBlockId)
  [[ -n "$tip" ]] && ((tip >= 2)) || die "$1: no chain to keep (next block ${tip:-?})"
  id=$((tip - 1))
  hash=$(block_hash beacon "$id")
  [[ -n "$hash" ]] || die "$1: the beacon serves no block ${id}"
  echo "$tip $id $hash"
}

stop_network || true
network_up
wait_for_beacon_rpc 60

echo -e "${BLUE}═══ L-SMOKE-COLD-RESTART: a chain with transfers on it ═══${NC}"
load_accounts "$accounts" 20
timeout 300 "$client" -b --host "$(relay_multiaddr)" load --accounts "$accounts" --mix tx_add -r 10 -d 10 \
  --drain 60 --json "${TEST_DIR}/cold-restart-first.json" >"${TEST_DIR}/cold-restart-first.log" 2>&1 ||
  die "load (first) failed"
load_check "${TEST_DIR}/cold-restart-first.json" "r['taken'] == r['validSent'] == r['included']" \
  "transfers taken and included before the blackout"

echo -e "${BLUE}═══ L-SMOKE-COLD-RESTART blackout: the beacon back ${BEACON_LATE} s after the rest ═══${NC}"
read -r tip0 kept_id kept_hash <<<"$(before blackout)"
blackout
launch_followers
sleep "$BEACON_LATE"
for name in $(followers); do
  kill -0 "$(pid_for_name "$name")" 2>/dev/null || die "${name} exited while its upstream was down ${BEACON_LATE} s"
done
echo -e "${GREEN}  ✓ the relay and the miners wait for their upstream (${BEACON_LATE} s, none exited)${NC}"
started=$SECONDS
start_beacon
await_followers "$STARTUP_WINDOW"
echo -e "${GREEN}  ✓ every node ready again ($((SECONDS - started)) s after the beacon started)${NC}"
history_kept "$kept_id" "$kept_hash"
back blackout "$tip0" "$started"

if [[ "$PAST_WINDOW" == "1" ]]; then
  echo -e "${BLUE}═══ L-SMOKE-COLD-RESTART past window: the beacon back after ${STARTUP_WINDOW} s ═══${NC}"
  read -r tip0 kept_id kept_hash <<<"$(before past-window)"
  blackout
  launch_followers
  went=$SECONDS
  deadline=$((SECONDS + STARTUP_WINDOW + 90))
  while ((SECONDS < deadline)); do
    alive=0
    for name in $(followers); do
      kill -0 "$(pid_for_name "$name")" 2>/dev/null && alive=$((alive + 1))
    done
    ((alive == 0)) && break
    sleep 5
  done
  ((alive == 0)) || die "past window: ${alive} node(s) still waiting $((SECONDS - went)) s after their upstream went"
  # A supervisor restarts on failure: each exits non-zero and says why.
  for name in $(followers); do
    rc=0
    wait "$(pid_for_name "$name")" || rc=$?
    ((rc != 0)) || die "past window: ${name} exited 0; a supervisor restarting on failure would leave it down"
    grep -aq 'onStart() failed' "${TEST_DIR}/${name}/console.log" || die "past window: ${name} did not say why it exited"
  done
  rm -f "$PID_FILE" # only the followers were in it, all gone
  echo -e "${GREEN}  ✓ past window: the relay and the miners gave up, each exited non-zero saying why ($((SECONDS - went)) s)${NC}"
  started=$SECONDS
  start_beacon
  launch_followers # what a supervisor does: start them again
  await_followers 120
  echo -e "${GREEN}  ✓ past window: every node ready once started again ($((SECONDS - started)) s)${NC}"
  history_kept "$kept_id" "$kept_hash"
  back past-window "$tip0" "$started"
fi

stop_network || true
echo -e "${GREEN}L-SMOKE-COLD-RESTART PASSED${NC}"

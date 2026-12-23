#!/usr/bin/env bash
# L-SMOKE-MIXED: nodes of the last 4.x library (lib-v4.5.0) and of this build in one network, programs off
# (docs/ops/RELEASE.md § Networks and formats). Two topologies:
#   A: the old beacon and miner1; this build's relay, miners 2 and 3 and pp-client;
#   B: the network made by the old beacon, relay and miner1, then the beacon upgraded first, as an operator upgrades
#      one: this build's beacon, miners 2 and 3 and pp-client with the old relay and miner1.
# Both run on a genesis the old library made: a network is never joined by nodes older than the build that made its
# genesis (docs/ops/RELEASE.md), whose config they may not read.
# Each runs, checking after each step that every node holds the same block at the same height:
#   1. a config update (heartbeatSlots): pending on every node, a genesis renewal made while it is pending, then in
#      force from its epoch, whose first block is a checkpoint; a second update sent while it is pending is
#      refused by each version;
#   2. the new heartbeat cadence: an idle chain sealed by the old miner and by a new one at the new cadence;
#   3. a program account's creation refused by each version;
#   4. genesis renewals and checkpoints both ways: some sealed by the old miner and taken by this build's nodes, some
#      by a new miner and taken by the old nodes (the write no operator triggers, carrying the config as it is);
#   5. a fresh relay of this build syncing from block 0 the history the mixed network made;
#   6. the old nodes upgraded in place, each on its data directory: the network goes on.
#
# Usage:
#   PP_LEDGER_SMOKE_OLD_BUILD_DIR=<a build of lib-v4.5.0> ./scripts/test/pp_ledger_mixed_smoke.sh [A|B]
set -euo pipefail

TOPOLOGY="${1:-A}"
case "$TOPOLOGY" in
  A) export PP_LEDGER_SMOKE_OLD_NODES="beacon miner1" ;;
  B) export PP_LEDGER_SMOKE_OLD_NODES="beacon relay miner1" ;;
  *)
    echo "Usage: $0 [A|B]" >&2
    exit 2
    ;;
esac
: "${PP_LEDGER_SMOKE_OLD_BUILD_DIR:?set PP_LEDGER_SMOKE_OLD_BUILD_DIR to a build of the old library}"
# Epochs long enough that a config update sent early in one waits across a genesis renewal; renewals far enough
# apart that an idle chain seals heartbeats between them.
export PP_LEDGER_SMOKE_SLOTS_PER_EPOCH="${PP_LEDGER_SMOKE_SLOTS_PER_EPOCH:-60}"
export PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS="${PP_LEDGER_SMOKE_CHECKPOINT_MIN_BLOCKS:-20}"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# shellcheck source=pp_ledger_smoke_lib.sh
source "${ROOT}/scripts/test/pp_ledger_smoke_lib.sh"

NEW_HEARTBEAT=4
NODES=(beacon relay miner1 miner2 miner3)
OP_DIR="${TEST_DIR}/mixed"

# ---- Reading each node ----

node_host() {
  case "$1" in
    beacon) beacon_multiaddr ;;
    relay) relay_multiaddr ;;
    relay2) cat "${MULTIADDR_DIR}/relay2" 2>/dev/null || true ;;
    miner*) miner_multiaddr "${1#miner}" ;;
  esac
}

node_client() { # node, pp-client arguments…
  local node=$1 flag=-b
  shift
  [[ "$node" == miner* ]] && flag=-m
  run_pp_client "$flag" --host "$(node_host "$node")" "$@"
}

node_next_block_id() {
  local out
  out=$(node_client "$1" status 2>/dev/null) || return 1
  parse_next_block_id "$out"
}

# Block $2 as node $1 holds it: "hash slot epoch slotLeader genesis-renewal(0|1) record-types".
node_block() {
  node_client "$1" block "$2" 2>/dev/null | python3 -c '
import json, sys
text = sys.stdin.read()
b = json.loads(text[text.index("{"):])
blk = b["block"]
records = blk.get("records", [])
def genesis_renewal(r):
    if r.get("type") != "renewal":
        return False
    stack = [r]
    while stack:
        x = stack.pop()
        if isinstance(x, dict):
            if x.get("walletId") == 0:
                return True
            stack.extend(x.values())
        elif isinstance(x, list):
            stack.extend(x)
    return False
print(b["hash"], blk["slot"], blk["epoch"], blk["slotLeader"], int(any(genesis_renewal(r) for r in records)),
      ",".join(r.get("type", "?") for r in records) or "-")
'
}

# Block $2 once node $1 holds it ("hash slot …", as node_block), waiting at most $3 seconds (0 when it must be held
# already). Fails when the block does not come or is not read, so a caller dies rather than read an empty line.
block_line() {
  local node=$1 i=$2 end=$((SECONDS + ${3:-0})) next out
  while true; do
    next=$(node_next_block_id "$node") || next=0
    if ((next > i)) && out=$(node_block "$node" "$i") && [[ -n "$out" ]]; then
      echo "$out"
      return 0
    fi
    ((SECONDS < end)) || return 1
    sleep 2
  done
}

# Node $1's config: "<heartbeatSlots in force> <pending epoch or -> <pending heartbeatSlots or ->".
node_config() {
  node_client "$1" config 2>/dev/null | python3 -c '
import re, sys
force, pending = None, None
for line in sys.stdin:
    hb = re.search(r"heartbeatSlots: (\d+)", line)
    if line.startswith("Config in force") and hb:
        force = hb.group(1)
    m = re.match(r"Pending from epoch (\d+)", line)
    if m and hb:
        pending = (m.group(1), hb.group(1))
if force is None:
    sys.exit(1)
print(force, *(pending or ("-", "-")))
'
}

# Every node in NODES holds the same block at the highest height all of them hold (at least $1); die after 90 s.
tips_agree() {
  local least=${1:-1} what=${2:-} deadline=$((SECONDS + 90)) node next low hash first mismatch
  while true; do
    low=""
    for node in "${NODES[@]}"; do
      next=$(node_next_block_id "$node") || next=0
      [[ -n "$next" ]] || next=0
      [[ -z "$low" || "$next" -lt "$low" ]] && low=$next
    done
    if ((low - 1 >= least)); then
      first="" mismatch=""
      for node in "${NODES[@]}"; do
        hash=$(node_block "$node" $((low - 1)) | cut -d' ' -f1) || hash="?"
        [[ -z "$first" ]] && first=$hash
        [[ "$hash" == "$first" ]] || mismatch+=" ${node}=${hash}"
      done
      if [[ -z "$mismatch" && "$first" != "?" ]]; then
        echo -e "${GREEN}✓ Every node holds block $((low - 1)) as ${first:0:18}…${what:+ ($what)}${NC}"
        return 0
      fi
      ((SECONDS < deadline)) || die "L-SMOKE-MIXED: the nodes differ at block $((low - 1)): ${first}${mismatch}"
    fi
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: not every node reached block ${least} (lowest next ${low})"
    sleep 2
  done
}

# Wait until every node's config reads "$1" (node_config's form); die after $2 s.
wait_for_config() {
  local want=$1 max_wait=${2:-180} deadline node got all
  deadline=$((SECONDS + max_wait))
  while true; do
    all=1
    for node in "${NODES[@]}"; do
      got=$(node_config "$node") || got="?"
      [[ "$got" == "$want" ]] || all=0
    done
    ((all)) && return 0
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: the config is not \"${want}\" on every node (${got} on ${node})"
    sleep 2
  done
}

beacon_status_field() { # field → its number in the beacon's STATUS, as the relay serves it
  fetch_beacon_state 2>/dev/null | sed -n "s/.*\"$1\": *\([0-9]*\).*/\1/p" | head -1
}

# ---- Config updates ----

# A config update setting heartbeatSlots to $2, built from the config in force under a checked tip, signed by the
# three admin keys into $OP_DIR/$1.signed.json.
build_heartbeat_update() {
  local name=$1 slots=$2 genesis i copies=()
  mkdir -p "$OP_DIR"
  genesis=$(genesis_hash_hex)
  [[ -n "$genesis" ]] || die "L-SMOKE-MIXED: no genesis hash"
  run_pp_client -b --host "$(relay_multiaddr)" op config-set --genesis-hash "${genesis#0x}" \
    --heartbeat-slots "$slots" -o "$OP_DIR/$name.json" >/dev/null || die "L-SMOKE-MIXED: op config-set ($name) failed"
  for i in 1 2 3; do
    cp "$OP_DIR/$name.json" "$OP_DIR/$name.copy$i.json"
    run_pp_client op sign "$OP_DIR/$name.copy$i.json" -k "${TEST_DIR}/keys/genesis$i.key" >/dev/null ||
      die "L-SMOKE-MIXED: op sign ($name) failed"
    copies+=("$OP_DIR/$name.copy$i.json")
  done
  run_pp_client op merge "${copies[@]}" -o "$OP_DIR/$name.signed.json" >/dev/null ||
    die "L-SMOKE-MIXED: op merge ($name) failed"
}

# ---- Scenarios ----

# 1. A config update pending across a genesis renewal, in force from its epoch at a checkpoint; a second one refused.
run_config_update() {
  echo -e "${BLUE}═══ 1. A config update across its epoch and a checkpoint (topology ${TOPOLOGY}) ═══${NC}"
  local before slot epoch from node out
  before=$(node_config relay) || die "L-SMOKE-MIXED: no config from the relay"
  [[ "$before" == "${SLOTS_PER_EPOCH} - -" ]] || die "L-SMOKE-MIXED: unexpected config at start: ${before}"
  # Both built from the config in force; the second is sent once the first is pending.
  build_heartbeat_update heartbeat "$NEW_HEARTBEAT"
  build_heartbeat_update second $((NEW_HEARTBEAT + 2))

  # Sent early in an epoch, so that the blocks sent below make the genesis account due again before the next one.
  local deadline=$((SECONDS + 3 * SLOTS_PER_EPOCH * SLOT_DURATION))
  while true; do
    slot=$(beacon_status_field currentSlot)
    [[ -n "$slot" ]] && ((slot % SLOTS_PER_EPOCH < 3)) && break
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: no epoch start seen"
    sleep 1
  done
  epoch=$(beacon_status_field currentEpoch)
  from=$(node_next_block_id relay)
  # At the beacon, whose build may be newer than the relay's: what each version takes into blocks is checked below.
  run_pp_client -b --host "$(node_host beacon)" op submit "$OP_DIR/heartbeat.signed.json" ||
    die "L-SMOKE-MIXED: the config update was refused"
  wait_for_config "${SLOTS_PER_EPOCH} $((epoch + 1)) ${NEW_HEARTBEAT}" 60
  echo -e "${GREEN}✓ Pending on every node from epoch $((epoch + 1))${NC}"

  # One pending at a time: each version refuses the second at its door.
  for node in beacon relay; do
    if out=$(run_pp_client -b --host "$(node_host "$node")" op submit "$OP_DIR/second.signed.json" 2>&1); then
      die "L-SMOKE-MIXED: ${node} took a second config update while one is pending"
    fi
    grep -q "already pending" <<<"$out" || die "L-SMOKE-MIXED: ${node} refused the second update otherwise: ${out}"
  done
  echo -e "${GREEN}✓ A second update while one is pending: refused by the beacon and the relay${NC}"

  # A genesis renewal while it is pending, which carries the pending update: the update wrote the genesis account,
  # which falls due again checkpoint.minBlocks blocks later. Blocks come from transactions sent meanwhile.
  local i=$from next line blk_epoch renewal types renewal_at="" config_at=""
  while [[ -z "$renewal_at" ]]; do
    inject_transactions_for_block_production >/dev/null 2>&1 || true
    next=$(node_next_block_id relay) || next=$i
    while ((i < next)); do
      line=$(block_line relay "$i") || die "L-SMOKE-MIXED: block ${i} not served"
      read -r _ _ blk_epoch _ renewal types <<<"$line"
      ((blk_epoch == epoch)) || die "L-SMOKE-MIXED: no genesis renewal while the update was pending (to block ${i})"
      [[ -z "$config_at" && ",${types}," == *",config,"* ]] && config_at=$i
      if [[ -n "$config_at" ]] && ((i > config_at && renewal == 1)); then
        renewal_at=$i
        break
      fi
      i=$((i + 1))
    done
  done
  tips_agree "$renewal_at" "a genesis renewal at block ${renewal_at} while the update is pending"

  wait_for_config "${NEW_HEARTBEAT} - -" $((3 * SLOTS_PER_EPOCH * SLOT_DURATION))
  echo -e "${GREEN}✓ heartbeatSlots ${NEW_HEARTBEAT} in force on every node, the second update nowhere${NC}"
  # The update's epoch opens with a checkpoint: its first block opens with the genesis renewal.
  while true; do
    i=$((i + 1))
    line=$(block_line relay "$i" $((2 * SLOTS_PER_EPOCH * SLOT_DURATION))) ||
      die "L-SMOKE-MIXED: no block ${i} after the update came into force"
    read -r _ _ blk_epoch _ renewal types <<<"$line"
    ((blk_epoch > epoch)) && break
  done
  ((blk_epoch == epoch + 1 && renewal == 1)) ||
    die "L-SMOKE-MIXED: block ${i}, the first of epoch ${blk_epoch}, is no checkpoint (${types})"
  tips_agree "$i" "the checkpoint at block ${i} that opens the update's epoch"
}

# 2. The new cadence: idle blocks at heartbeatSlots, sealed by the old miner and by a new one.
run_heartbeat_cadence() {
  echo -e "${BLUE}═══ 2. Heartbeats at the new cadence (topology ${TOPOLOGY}) ═══${NC}"
  local old_miner new1 new2 next from i line hash slot epoch leader prev_slot="" old_seen="" new_seen=""
  old_miner=$(miner_account_id 1)
  new1=$(miner_account_id 2)
  new2=$(miner_account_id 3)
  from=$(node_next_block_id relay)
  local deadline=$((SECONDS + 40 * NEW_HEARTBEAT * SLOT_DURATION))
  i=$((from - 1))
  line=$(block_line relay "$i") || die "L-SMOKE-MIXED: block ${i} not served"
  read -r _ prev_slot _ <<<"$line"
  while [[ -z "$old_seen" || -z "$new_seen" ]]; do
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: no heartbeat at the new cadence from ${old_seen:-the old miner}${new_seen:+}${new_seen:- and a new one}"
    next=$(node_next_block_id relay) || next=$((i + 1))
    if ((i + 1 >= next)); then
      sleep 2
      continue
    fi
    i=$((i + 1))
    line=$(block_line relay "$i") || die "L-SMOKE-MIXED: block ${i} not served"
    read -r hash slot epoch leader _ <<<"$line"
    if ((slot - prev_slot == NEW_HEARTBEAT)); then
      [[ "$leader" == "$old_miner" ]] && old_seen=$i
      [[ "$leader" == "$new1" || "$leader" == "$new2" ]] && new_seen=$i
    fi
    prev_slot=$slot
  done
  echo -e "${GREEN}✓ Heartbeats ${NEW_HEARTBEAT} slots apart: block ${old_seen} by the old miner, ${new_seen} by a new one${NC}"
  tips_agree "$((old_seen > new_seen ? old_seen : new_seen))" "every node took both"
}

# 3. A program account's creation, with programs off: each version refuses it.
run_program_refused() {
  echo -e "${BLUE}═══ 3. A program account refused with programs off (topology ${TOPOLOGY}) ═══${NC}"
  local alice=$((1 << 30)) series=$(((1 << 30) + 100)) node out
  for node in beacon relay; do
    if out=$(run_pp_client -b --host "$(node_host "$node")" program series create --from "$alice" \
      -k "${TEST_DIR}/keys/alice.key" -f 100 --id "$series" --domain smoke:mixed --period-seconds 4 \
      --deadline-seconds 600 --grace-seconds 86400 --kept 2 --bond $((series + 1)) --late-fee 100 \
      --amount 20000 2>&1); then
      die "L-SMOKE-MIXED: ${node} took a program account's creation with programs off"
    fi
    grep -q "no program is on" <<<"$out" || die "L-SMOKE-MIXED: ${node} refused the program otherwise: ${out}"
  done
  for node in "${NODES[@]}"; do
    if node_client "$node" account "$series" >/dev/null 2>&1; then
      die "L-SMOKE-MIXED: ${node} holds the program account"
    fi
  done
  echo -e "${GREEN}✓ Refused by the beacon and the relay; no node holds the account${NC}"
  tips_agree 1 "after the refusals"
}

# 4. Genesis renewals and checkpoints both ways, from block 1: one of each sealed by the old miner and one by a new
# miner, every node holding the same blocks. A checkpoint is an epoch's first block, opened by the genesis renewal.
run_renewals_across_versions() {
  echo -e "${BLUE}═══ 4. Genesis renewals and checkpoints across versions (topology ${TOPOLOGY}) ═══${NC}"
  local old_miner new1 new2 i=1 next line slot epoch leader renewal by prev_epoch
  local renewal_old="" renewal_new="" checkpoint_old="" checkpoint_new=""
  old_miner=$(miner_account_id 1)
  new1=$(miner_account_id 2)
  new2=$(miner_account_id 3)
  line=$(block_line relay 0) || die "L-SMOKE-MIXED: block 0 not served"
  read -r _ _ prev_epoch _ <<<"$line"
  local deadline=$((SECONDS + 16 * SLOTS_PER_EPOCH * SLOT_DURATION))
  while [[ -z "$renewal_old" || -z "$renewal_new" || -z "$checkpoint_old" || -z "$checkpoint_new" ]]; do
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: to block ${i}, genesis renewals by the old miner ${renewal_old:-none}, \
by a new one ${renewal_new:-none}; checkpoints by the old miner ${checkpoint_old:-none}, by a new one ${checkpoint_new:-none}"
    next=$(node_next_block_id relay) || next=$i
    if ((i >= next)); then
      inject_transactions_for_block_production >/dev/null 2>&1 || true
      sleep 2
      continue
    fi
    line=$(block_line relay "$i") || die "L-SMOKE-MIXED: block ${i} not served"
    read -r _ slot epoch leader renewal _ <<<"$line"
    by=""
    [[ "$leader" == "$old_miner" ]] && by=old
    [[ "$leader" == "$new1" || "$leader" == "$new2" ]] && by=new
    if ((renewal == 1)) && [[ -n "$by" ]]; then
      [[ "$by" == old && -z "$renewal_old" ]] && renewal_old=$i
      [[ "$by" == new && -z "$renewal_new" ]] && renewal_new=$i
      if ((epoch != prev_epoch)); then
        [[ "$by" == old && -z "$checkpoint_old" ]] && checkpoint_old=$i
        [[ "$by" == new && -z "$checkpoint_new" ]] && checkpoint_new=$i
      fi
    fi
    prev_epoch=$epoch
    i=$((i + 1))
  done
  tips_agree $((i - 1)) "every node took them"
  echo -e "${GREEN}✓ Genesis renewals sealed by the old miner (block ${renewal_old}) and a new one (${renewal_new}); \
checkpoints by the old miner (${checkpoint_old}) and a new one (${checkpoint_new})${NC}"
}

# 5. A fresh relay of this build syncs the mixed history from block 0.
run_replay() {
  echo -e "${BLUE}═══ 5. A fresh relay of this build syncs the history from block 0 (topology ${TOPOLOGY}) ═══${NC}"
  start_relay relay2 "$RELAY2_PORT"
  NODES+=(relay2)
  local next
  next=$(node_next_block_id relay)
  tips_agree $((next - 1)) "relay2 synced"
  node_block relay2 1 >/dev/null || die "L-SMOKE-MIXED: relay2 does not hold block 1"
  [[ "$(node_config relay2)" == "${NEW_HEARTBEAT} - -" ]] || die "L-SMOKE-MIXED: relay2 reads another config"
  echo -e "${GREEN}✓ relay2 holds every block from 1, the same tip and the config in force${NC}"
}

# 5. Each old node upgraded in place: stopped, then this build on its data directory.
# Old node $1 stopped and started again with this build on its own data directory; the network goes on.
upgrade_node() {
  local node=$1 signed before next
  before=$(node_next_block_id relay)
  stop_node "$node"
  OLD_NODES=${OLD_NODES//$node/}
  case "$node" in
    beacon) start_beacon ;;
    relay) start_relay ;;
    miner*) start_miner "${node#miner}" ;;
  esac
  # Blocks from transactions sent meanwhile: before the update an idle chain seals a heartbeat only once an epoch.
  local deadline=$((SECONDS + 3 * SLOTS_PER_EPOCH * SLOT_DURATION))
  until next=$(node_next_block_id relay) && ((next >= before + 3)); do
    ((SECONDS < deadline)) || die "L-SMOKE-MIXED: no blocks after upgrading ${node} (next ${next:-?}, from ${before})"
    inject_transactions_for_block_production >/dev/null 2>&1 || true
    sleep 2
  done
  next=$(node_next_block_id relay)
  tips_agree $((next - 1)) "${node} upgraded"
  if [[ "$node" == beacon ]]; then
    signed=$(run_pp_client -b --host "$(relay_multiaddr)" status 2>/dev/null |
      sed -n 's/^Signed tip: block \([0-9]*\).*/\1/p')
    [[ -n "$signed" ]] && ((signed >= before)) || die "L-SMOKE-MIXED: the upgraded beacon signs no new tip"
    echo -e "${GREEN}✓ The upgraded beacon signs: tip ${signed}${NC}"
  fi
}

# 6. The old nodes left upgraded in place, one at a time.
run_upgrade_in_place() {
  echo -e "${BLUE}═══ 6. The old nodes upgraded in place (topology ${TOPOLOGY}) ═══${NC}"
  local node
  for node in $OLD_NODES; do
    upgrade_node "$node"
  done
  echo -e "${GREEN}✓ Every old node upgraded in place; the network goes on${NC}"
}

stop_network || true
clear_network || true
verify_build
mkdir -p "$TEST_DIR" "$MULTIADDR_DIR"
echo -e "${BLUE}L-SMOKE-MIXED, topology ${TOPOLOGY}: ${PP_LEDGER_SMOKE_OLD_NODES} from ${OLD_BUILD_DIR}${NC}"
network_up
inject_transactions_for_block_production
tips_agree 2 "at start"
if [[ "$TOPOLOGY" == B ]]; then
  echo -e "${BLUE}═══ 0. The beacon upgraded first (topology B) ═══${NC}"
  upgrade_node beacon
fi

run_config_update
run_heartbeat_cadence
run_program_refused
run_renewals_across_versions
run_replay
run_upgrade_in_place
stop_network || true
echo -e "${GREEN}L-SMOKE-MIXED (topology ${TOPOLOGY}) PASSED${NC}"

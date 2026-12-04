#!/usr/bin/env python3
"""Generate grafana-dashboard.json (pp-ledger networks) from the docs/contracts/NODE_METRICS.md series.

Usage: python3 deploy/monitoring/gen_grafana_dashboard.py > deploy/monitoring/grafana-dashboard.json

The series come from pp-http in --metrics-only mode beside each node, scraped by the host's OpenTelemetry Collector,
which adds host_name and deployment_environment (README.md). As pp-node's generator (people-post/pp-node,
packaging/pp-node/monitoring), whose layout and options this follows. The committed file uses the defaults: a data
source variable, environments and nodes read from the series. A deployment that provisions the dashboard passes its
own values instead:

  --datasource UID     a fixed Prometheus data source; twice or more: every query runs on each (Grafana's Mixed
                       data source), for networks that write to different stores
  --env LABEL=VALUE    a fixed environment choice (repeatable), in place of the values read from the series
  --uid, --title       the dashboard's uid and title
  --tag TAG            an extra tag (repeatable)
  --read-only          not editable in Grafana (a provisioned dashboard)
"""
import argparse
import json
import sys

# Every query's data source, replaced in finish() by the mode the arguments ask for.
DS = {"type": "prometheus", "uid": "${datasource}"}
SEL = 'deployment_environment=~"$env",host_name=~"$host"'

panels = []
_id = [0]
_y = [0]


def nid():
    _id[0] += 1
    return _id[0]


def row(title):
    panels.append({"type": "row", "title": title, "id": nid(), "collapsed": False,
                   "gridPos": {"h": 1, "w": 24, "x": 0, "y": _y[0]}, "panels": []})
    _y[0] += 1


_x = [0]


def place(w, h):
    if _x[0] + w > 24:
        _x[0] = 0
        _y[0] += h
    pos = {"h": h, "w": w, "x": _x[0], "y": _y[0]}
    _x[0] += w
    return pos


def end_row(h):
    _x[0] = 0
    _y[0] += h


def ts(title, targets, unit="short", w=8, h=8, desc="", stack=False):
    panels.append({
        "type": "timeseries", "title": title, "id": nid(), "datasource": DS, "description": desc,
        "gridPos": place(w, h),
        "fieldConfig": {"defaults": {"unit": unit, "custom": {
            "fillOpacity": 10, "showPoints": "never",
            "stacking": {"mode": "normal" if stack else "none"}}}, "overrides": []},
        "options": {"legend": {"displayMode": "list", "placement": "bottom"},
                    "tooltip": {"mode": "multi", "sort": "desc"}},
        "targets": [{"datasource": DS, "expr": e, "legendFormat": l, "refId": chr(65 + i)}
                    for i, (e, l) in enumerate(targets)],
    })


def stat(title, expr, legend, unit="short", w=6, h=4, desc="", mappings=None, bad=None):
    panels.append({
        "type": "stat", "title": title, "id": nid(), "datasource": DS, "description": desc,
        "gridPos": place(w, h),
        # bad: a count that should be 0 shows in this colour once it is not.
        "fieldConfig": {"defaults": {"unit": unit, "mappings": mappings or [], "color": {"mode": "thresholds"},
                                     "thresholds": {"mode": "absolute", "steps": (
                                         [{"color": "green", "value": None}, {"color": bad, "value": 1}] if bad
                                         else [{"color": "text", "value": None}])}},
                        "overrides": []},
        # A total: with several data sources (Mixed) each returns its own count, summed here.
        "transformations": [{"id": "seriesToRows", "options": {}}],
        "options": {"reduceOptions": {"calcs": ["sum"], "fields": "/^Value$/", "values": False},
                    "colorMode": "value", "graphMode": "none", "textMode": "value"},
        "targets": [{"datasource": DS, "expr": expr, "legendFormat": legend, "refId": "A",
                     "instant": True}],
    })


def table(title, expr, w=12, h=8, desc="", rename=None):
    panels.append({
        "type": "table", "title": title, "id": nid(), "datasource": DS, "description": desc,
        "gridPos": place(w, h),
        "fieldConfig": {"defaults": {}, "overrides": []},
        "options": {"showHeader": True},
        "transformations": [{"id": "labelsToFields", "options": {}}, {"id": "merge", "options": {}},
                            {"id": "organize", "options": {"excludeByName": {"Time": True}, "renameByName": rename or {}}}],
        "targets": [{"datasource": DS, "expr": expr, "legendFormat": "", "refId": "A", "instant": True,
                     "format": "table"}],
    })


def node_table(title, columns, w=24, h=12, desc=""):
    """One row per node, a column per query.

    `columns`: (key, expr, header, overrides). `expr` gives one number per node (`host_name` and
    `deployment_environment`); each query is tagged with `col=<key>` and carries the node's role and version
    (joined from pp_ledger_info and pp_ledger_build_info), and Grafana's "join by labels" makes the rows.
    """
    info = (f"max by (host_name, deployment_environment, version) (pp_ledger_build_info{{{SEL}}}) "
            f"* on (host_name, deployment_environment) group_left (role) "
            f"max by (host_name, deployment_environment, role) (pp_ledger_info{{{SEL}}})")
    rename = {"host_name": "Node", "deployment_environment": "Network", "role": "Role", "version": "Version"}
    overrides = []
    for key, _expr, header, field in columns:
        rename[key] = header
        if field:
            overrides.append({"matcher": {"id": "byName", "options": header}, "properties": field})
    panels.append({
        "type": "table", "title": title, "id": nid(), "datasource": DS, "description": desc,
        "gridPos": place(w, h),
        "fieldConfig": {"defaults": {"custom": {"align": "auto", "filterable": True}}, "overrides": overrides},
        "options": {"showHeader": True, "cellHeight": "sm", "sortBy": [{"displayName": "Node", "desc": False}],
                    "footer": {"show": False}},
        "transformations": [
            {"id": "joinByLabels", "options": {"value": "col",
                                               "join": ["host_name", "deployment_environment", "role", "version"]}},
            {"id": "organize", "options": {"renameByName": rename}},
        ],
        "targets": [{"datasource": DS, "refId": key, "column": key, "instant": True, "range": False,
                     "format": "time_series", "legendFormat": "",
                     "expr": f'label_replace(({expr}) * on (host_name, deployment_environment) group_left (role, version) '
                             f'{info}, "col", "{key}", "", "")'}
                    for key, expr, _header, _field in columns],
    })


def mapping(values):
    """Value mappings: {value: (text, color)}."""
    return [{"type": "value", "options": {str(v): {"text": t, "color": c, "index": i}
                                          for i, (v, (t, c)) in enumerate(values.items())}}]


YES_NO = {"1": ("✓", "green"), "0": ("✗", "red")}
FLAG = {"1": ("yes", "red"), "0": ("–", "text")}
# A node is its host name in its network: networks may reuse a host name, and their series stay apart.
H = "{{host_name}} | {{deployment_environment}}"
BY = "host_name, deployment_environment"
cell = {"id": "custom.cellOptions", "value": {"type": "color-text"}}

row("Networks")
stat("Nodes up", f"count(max by ({BY}) (pp_ledger_up{{{SEL}}} == 1)) or vector(0)", "",
     desc="Nodes that answered their exporter and whose server thread is reporting.")
stat("Nodes down", f"count(max by ({BY}) (max_over_time(pp_ledger_info{{{SEL}}}[1d])) "
     f"unless max by ({BY}) (pp_ledger_up{{{SEL}}} == 1)) or vector(0)", "",
     desc="Nodes seen in the last 24 h that do not answer now: stopped, stuck, or their exporter or collector is.",
     bad="red")
stat("Not ready", f"count(pp_ledger_ready{{{SEL}}} == 0) or vector(0)", "",
     desc="Up but not ready: syncing, behind the upstream, halted or standing down.", bad="orange")
stat("Halted / standing down / recovery",
     f"count(pp_ledger_halted{{{SEL}}} == 1 or pp_ledger_standing_down{{{SEL}}} == 1 "
     f"or pp_ledger_recovery_pending{{{SEL}}} == 1) or vector(0)", "",
     desc="Nodes halted on equivocation evidence, a beacon that stood down, or a recovery of the admin set pending: "
          "each is an incident.", bad="red")
end_row(4)
ts("Chain tip", [(f"max by (deployment_environment) (pp_ledger_next_block_id{{{SEL}}})", "{{deployment_environment}} next block"),
                 (f"max by (deployment_environment) (pp_ledger_signed_tip_height{{{SEL}}})", "{{deployment_environment}} signed tip")],
   desc="The highest next block id and signed tip any node of the network holds.")
ts("Blocks per minute", [(f"max by (deployment_environment) (deriv(pp_ledger_next_block_id{{{SEL}}}[10m])) * 60",
                          "{{deployment_environment}}")],
   desc="How fast the tip grows (10 min window). Blocks come when there is work, or a due miner's empty block.")
ts("Sync lag", [(f"pp_ledger_sync_lag_blocks{{{SEL}}}", H)], unit="short",
   desc="Relays and miners: blocks behind their upstream's signed tip.")
end_row(8)
table("Node versions", f"count by (version, deployment_environment) (pp_ledger_build_info{{{SEL}}})",
      desc="How many nodes run each version, per network.",
      rename={"deployment_environment": "Network", "version": "Version", "Value": "Nodes"})
ts("Beacon generation", [(f"max by (deployment_environment) (pp_ledger_beacon_generation{{{SEL}}})",
                          "{{deployment_environment}}")],
   w=12, desc="The beacon generation in force: it rises with a key rotation or a promotion.")
end_row(8)

row("Nodes")
node_table("Nodes", [
    ("up", f"max by ({BY}) (pp_ledger_up{{{SEL}}})", "Up", [{"id": "mappings", "value": mapping(YES_NO)}, cell]),
    ("ready", f"max by ({BY}) (pp_ledger_ready{{{SEL}}})", "Ready", [{"id": "mappings", "value": mapping(YES_NO)}, cell]),
    ("uptime", f"max by ({BY}) (time() - pp_ledger_process_start_time_seconds{{{SEL}}})", "Uptime",
     [{"id": "unit", "value": "dtdurations"}]),
    ("lag", f"max by ({BY}) (pp_ledger_sync_lag_blocks{{{SEL}}})", "Lag (blocks)", None),
    ("sync", f"max by ({BY}) (pp_ledger_last_sync_age_seconds{{{SEL}}})", "Last sync", [{"id": "unit", "value": "s"}]),
    ("links", f"max by ({BY}) (pp_ledger_links{{{SEL}}})", "Links", None),
    ("halted", f"max by ({BY}) (pp_ledger_halted{{{SEL}}})", "Halted", [{"id": "mappings", "value": mapping(FLAG)}, cell]),
], desc="One row per node: its network, role and version, whether it is up and ready, uptime, sync lag and age, links "
        "and the halt flag. Sort or filter by any column.")
end_row(12)

row("Miners")
ts("Blocks", [(f"sum by ({BY}) (rate(pp_ledger_blocks_sealed_total{{{SEL}}}[$__rate_interval])) * 60", H + " sealed"),
              (f"sum by ({BY}) (rate(pp_ledger_blocks_committed_total{{{SEL}}}[$__rate_interval])) * 60", H + " committed"),
              (f"sum by ({BY}) (rate(pp_ledger_blocks_abandoned_total{{{SEL}}}[$__rate_interval])) * 60", H + " abandoned")],
   unit="short", desc="Per minute: blocks a miner produced, of those committed on the beacon's signed tip, and those no "
                      "upstream took.")
ts("Seal delay", [(f"pp_ledger_last_seal_delay_seconds{{{SEL}}}", H)], unit="s",
   desc="How long after its slot ended a miner sealed its last block.")
ts("Miner peers", [(f"pp_ledger_miner_peers{{{SEL}}}", H)],
   desc="Relays and the beacon: peers that registered a miner through them in the last 10 minutes.")
end_row(8)

row("Beacon pool")
ts("Pool", [(f"pp_ledger_tx_pool_records{{{SEL}}}", H + " transactions"),
            (f"pp_ledger_tx_pool_oldest_age_seconds{{{SEL}}}", H + " oldest (s)")],
   desc="Transactions waiting in the beacon's pool, and how long the oldest has waited.")
ts("Pool flow", [(f"sum by ({BY}) (rate(pp_ledger_tx_pool_added_total{{{SEL}}}[$__rate_interval]))", H + " added"),
                 (f"sum by ({BY}) (rate(pp_ledger_tx_pool_included_total{{{SEL}}}[$__rate_interval]))", H + " included")],
   unit="ops")
ts("Pool refusals", [
    (f"sum by ({BY}) (rate(pp_ledger_tx_pool_full_total{{{SEL}}}[$__rate_interval]))", H + " pool full"),
    (f"sum by ({BY}) (rate(pp_ledger_tx_pool_sender_full_total{{{SEL}}}[$__rate_interval]))", H + " payer's share full"),
    (f"sum by ({BY}) (rate(pp_ledger_tx_pool_expired_total{{{SEL}}}[$__rate_interval]))", H + " expired"),
    (f"sum by ({BY}) (rate(pp_ledger_tx_pool_dropped_total{{{SEL}}}[$__rate_interval]))", H + " dropped")], unit="ops")
end_row(8)

row("Load")
ts("Requests by type", [(f"sum by (deployment_environment, type) (rate(pp_ledger_requests_total{{{SEL}}}[$__rate_interval]))",
                         "{{deployment_environment}} {{type}}")], unit="reqps", stack=True)
ts("Mean wait / service", [
    (f"sum by ({BY}) (rate(pp_ledger_request_wait_seconds_total{{{SEL}}}[$__rate_interval])) / "
     f"sum by ({BY}) (rate(pp_ledger_requests_total{{{SEL}}}[$__rate_interval]))", H + " wait"),
    (f"sum by ({BY}) (rate(pp_ledger_request_service_seconds_total{{{SEL}}}[$__rate_interval])) / "
     f"sum by ({BY}) (rate(pp_ledger_requests_total{{{SEL}}}[$__rate_interval]))", H + " service")], unit="s")
ts("Unserved", [(f"sum by ({BY}) (rate(pp_ledger_requests_busy_total{{{SEL}}}[$__rate_interval]))", H + " busy"),
                (f"sum by ({BY}) (rate(pp_ledger_requests_refused_total{{{SEL}}}[$__rate_interval]))", H + " refused"),
                (f"sum by ({BY}) (rate(pp_ledger_requests_expired_total{{{SEL}}}[$__rate_interval]))", H + " expired")],
   unit="reqps", desc="Busy: the queue was full. Refused: too large, peer not allowed, malformed. Expired: waited past "
                      "its client.")
end_row(8)
ts("Queue depth", [(f"pp_ledger_request_queue_depth{{{SEL}}}", H)])
ts("Run loop", [(f"pp_ledger_loop_turn_max_seconds{{{SEL}}}", H + " longest turn"),
                (f"rate(pp_ledger_loop_turns_slow_total{{{SEL}}}[$__rate_interval]) * 60", H + " slow turns / min")],
   desc="The longest run-loop turn in the last 10–20 s, and turns over a second: a slow handler delays the node's own "
        "work.")
ts("Report age", [(f"pp_ledger_report_age_seconds{{{SEL}}}", H)], unit="s",
   desc="Since the node's server thread last published: over 30 s, it is stuck.")
end_row(8)

row("Transport")
ts("Amp bytes", [(f"sum by ({BY}, direction) (rate(pp_ledger_amp_bytes_total{{{SEL}}}[$__rate_interval]))",
                  H + " {{direction}}")], unit="Bps")
ts("Reliable packets: retransmitted / lost", [
    (f'sum by ({BY}, event) (rate(pp_ledger_amp_reliable_packets_total{{{SEL},event=~"retransmitted|lost"}}[$__rate_interval]))',
     H + " {{event}}"),
    (f"sum by ({BY}) (rate(pp_ledger_amp_datagrams_rejected_total{{{SEL}}}[$__rate_interval]))", H + " rejected datagrams"),
    (f"sum by ({BY}) (rate(pp_ledger_udp_receive_drops_total{{{SEL}}}[$__rate_interval]))", H + " UDP drops")],
   unit="pps", desc="Any UDP drops under load: the receive buffer is too small (CONFIGURATION.md § udpBufferBytes).")
ts("Mean RTT", [(f"rate(pp_ledger_amp_rtt_seconds_sum{{{SEL}}}[$__rate_interval]) / "
                 f"rate(pp_ledger_amp_rtt_seconds_count{{{SEL}}}[$__rate_interval])", H)], unit="s")
end_row(8)

row("Process")
ts("Memory (RSS)", [(f"pp_ledger_resident_memory_bytes{{{SEL}}}", H)], unit="bytes")
ts("CPU", [(f"rate(pp_ledger_process_cpu_seconds_total{{{SEL}}}[$__rate_interval])", H)],
   unit="percentunit", desc="User + system CPU of the node, fraction of one core.")
ts("Threads / open fds", [(f"pp_ledger_process_threads{{{SEL}}}", H + " threads"),
                          (f"pp_ledger_process_open_fds{{{SEL}}}", H + " fds")])
end_row(8)
ts("Machine CPU",
   [(f'1 - avg by ({BY}) (rate(system_cpu_time_seconds_total{{{SEL},state="idle"}}[$__rate_interval])) '
     f"/ avg by ({BY}) (system_cpu_logical_count{{{SEL}}})", H)],
   unit="percentunit", w=12, desc="Whole machine (the collector's hostmetrics): the share of CPU time not idle.")
ts("Machine memory used", [(f'system_memory_utilization_ratio{{{SEL},state="used"}}', H)],
   unit="percentunit", w=12, desc="Whole machine (hostmetrics): used memory as a share of installed RAM.")
end_row(8)
def env_variable(envs):
    if not envs:
        return {"name": "env", "label": "Network", "type": "query", "datasource": DS,
                "query": {"query": "label_values(pp_ledger_build_info, deployment_environment)", "refId": "env"},
                "definition": "label_values(pp_ledger_build_info, deployment_environment)",
                "includeAll": True, "multi": True, "allValue": ".*", "refresh": 2, "current": {}, "hide": 0}
    return {"name": "env", "label": "Network", "type": "custom",
            "query": ", ".join(f"{label} : {value}" for label, value in envs),
            "includeAll": True, "multi": True, "allValue": ".*",
            "current": {"text": "All", "value": "$__all"}, "options": [], "hide": 0}


def host_variable(mixed):
    if mixed:
        # A query variable reads one data source; across several, the node filter is a regex to type.
        return {"name": "host", "label": "Node (regex)", "type": "textbox", "query": ".*",
                "current": {"text": ".*", "value": ".*"}, "hide": 0}
    return {"name": "host", "label": "Node", "type": "query", "datasource": DS,
            "query": {"query": 'label_values(pp_ledger_build_info{deployment_environment=~"$env"}, host_name)', "refId": "host"},
            "definition": 'label_values(pp_ledger_build_info{deployment_environment=~"$env"}, host_name)',
            "includeAll": True, "multi": True, "allValue": ".*", "refresh": 2, "current": {}, "hide": 0}


def apply_datasources(uids):
    """No uid: the data source variable. One: fixed. Several: Mixed, each query once per data source."""
    if len(uids) == 1:
        fixed = {"type": "prometheus", "uid": uids[0]}
        for p in panels:
            if "datasource" in p:
                p["datasource"] = fixed
                for t in p["targets"]:
                    t["datasource"] = fixed
    elif len(uids) > 1:
        for p in panels:
            if "datasource" not in p:
                continue
            p["datasource"] = {"type": "datasource", "uid": "-- Mixed --"}
            targets = []
            for t in p["targets"]:
                for n, uid in enumerate(uids):
                    ref = f"{t['column']}_{n}" if "column" in t else f"Q{len(targets)}"
                    targets.append(dict(t, datasource={"type": "prometheus", "uid": uid}, refId=ref))
            p["targets"] = targets


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--datasource", action="append", default=[], metavar="UID")
    ap.add_argument("--env", action="append", default=[], metavar="LABEL=VALUE")
    ap.add_argument("--uid", default="pp-ledger-networks")
    ap.add_argument("--title", default="pp-ledger networks")
    ap.add_argument("--tag", action="append", default=[])
    ap.add_argument("--read-only", action="store_true")
    args = ap.parse_args()
    envs = []
    for e in args.env:
        label, sep, value = e.partition("=")
        if not sep or not label.strip() or not value.strip():
            ap.error(f"--env takes LABEL=VALUE, not {e!r}")
        envs.append((label.strip(), value.strip()))

    apply_datasources(args.datasource)
    variables = []
    if not args.datasource:
        variables.append({"name": "datasource", "label": "Data source", "type": "datasource", "query": "prometheus",
                          "current": {}, "hide": 0})
    env = env_variable(envs)
    host = host_variable(len(args.datasource) > 1)
    if len(args.datasource) == 1:
        for v in (env, host):
            if v.get("datasource") is DS:
                v["datasource"] = {"type": "prometheus", "uid": args.datasource[0]}
    variables += [env, host]

    dashboard = {
        "title": args.title,
        "uid": args.uid,
        "description": "pp-ledger /metrics (docs/contracts/NODE_METRICS.md), pp-http --metrics-only beside each node, via the "
                       "OpenTelemetry Collector; host_name / deployment_environment labels come from the collector.",
        "tags": ["pp-ledger"] + [t for t in args.tag if t != "pp-ledger"],
        "timezone": "browser",
        "schemaVersion": 39,
        "version": 1,
        "editable": not args.read_only,
        "refresh": "1m",
        "time": {"from": "now-6h", "to": "now"},
        "templating": {"list": variables},
        "panels": panels,
    }
    for p in panels:
        for t in p.get("targets", []):
            t.pop("column", None)
    json.dump(dashboard, sys.stdout, indent=2)
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()

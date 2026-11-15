#!/usr/bin/env python3
"""
End-to-end experiment on the real Mininet testbed (run as root).

Timeline
  1. start the testbed (Mininet + OpenFlow REST controller)
  2. start the C++ engine (telemetry warm-up, baseline Dijkstra routing,
     tshark -> FIFO ingestion, then its decision loop)
  3. user traffic: TCP h1->h2 (2 Mb/s) and h1->h3 (1 Mb/s) for the whole run
  4. at --congest-at seconds: UDP h1->h2 at --udp-mbps (more than the 10 Mb/s
     link on the Dijkstra path) -> genuine queueing delay and drops
  5. collect iperf3 results, engine tournaments, switch flow counters
  6. write report.json + report.md with the before/after user experience

Nothing is scripted to "succeed": the engine decides by itself from probes;
the report shows whatever happened.
"""
import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
import time
import urllib.request

API = "http://127.0.0.1:8080"
ENGINE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def get(path, timeout=10):
    return json.load(urllib.request.urlopen(API + path, timeout=timeout))


def post(path, body, timeout=30):
    r = urllib.request.Request(API + path, data=json.dumps(body).encode(),
                               headers={"Content-Type": "application/json"}, method="POST")
    return json.load(urllib.request.urlopen(r, timeout=timeout))


def wait_file(path, t):
    end = time.time() + t
    while time.time() < end:
        if os.path.exists(path):
            return True
        time.sleep(0.5)
    return False


def write_json_atomic(path, obj, **kw):
    """Readers (the dashboard, this script's analyze) never see a half-written file."""
    tmp = path + ".tmp"
    with open(tmp, "w") as f:
        json.dump(obj, f, **kw)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, path)


def collect_traffic(timeout=25):
    """Read the iperf3 JSON results only once iperf3 has finished writing them.
    A client still running (stop requested early, interactive run) is stopped
    first; an unparsable/empty file stays None instead of being read half-written."""
    end = time.time() + timeout
    stopped = False
    while True:
        res = get("/traffic/results")
        pending = [t["tag"] for t in get("/traffic/list") if res.get(t["tag"]) is None]
        if not pending:
            return res
        if time.time() > end:
            if stopped:
                print(f"[run] no complete iperf3 result for: {pending}", flush=True)
                return res
            for tag in pending:
                post("/traffic/stop", {"tag": tag})
            stopped, end = True, time.time() + 8
        time.sleep(1)


def read_status(results):
    try:
        return json.load(open(os.path.join(results, "status.json")))
    except Exception:
        return None


_UNIT = {"K": 1e-3, "M": 1.0, "G": 1e3, "": 1e-6}
_SRV = re.compile(r"\]\s+([\d.]+)-([\d.]+)\s+sec\s+[\d.]+\s+\w?Bytes\s+([\d.]+)\s+(\w?)bits/sec\s+"
                  r"([\d.]+)\s+ms\s+(\d+)/(\d+)")


def udp_intervals(js):
    """Receiver-side per-second intervals. iperf3 returns the server's report
    as text (server_output_text) when the server runs as a daemon."""
    if not js:
        return [], None
    t0 = js.get("start", {}).get("timestamp", {}).get("timesecs") or 0
    out = []
    srv = js.get("server_output_json")
    if srv:
        for iv in srv.get("intervals", []):
            s = iv["sum"]
            out.append({"t": t0 + s["end"], "mbps": s["bits_per_second"] / 1e6,
                        "lost_pct": s.get("lost_percent", 0.0), "jitter_ms": s.get("jitter_ms", 0.0)})
        return out, t0
    for line in (js.get("server_output_text") or "").splitlines():
        m = _SRV.search(line)
        if not m or "receiver" in line:
            continue
        a, b = float(m.group(1)), float(m.group(2))
        if b - a < 0.5:
            continue
        lost, total = int(m.group(6)), int(m.group(7))
        out.append({"t": t0 + b, "mbps": float(m.group(3)) * _UNIT.get(m.group(4), 1.0),
                    "jitter_ms": float(m.group(5)), "lost_pct": 100.0 * lost / total if total else 0.0})
    return out, t0


def tcp_intervals(js):
    if not js:
        return []
    t0 = js.get("start", {}).get("timestamp", {}).get("timesecs") or 0
    out = []
    for iv in js.get("intervals", []):
        s = iv["sum"]
        st = iv.get("streams", [{}])[0]
        out.append({"t": t0 + s["end"], "mbps": s["bits_per_second"] / 1e6,
                    "rtt_ms": st.get("rtt", 0) / 1000.0, "retransmits": s.get("retransmits", 0)})
    return out


def summarise(rows, key, t_from, t_to):
    v = [r[key] for r in rows if t_from <= r["t"] < t_to]
    return {"n": len(v), "mean": (sum(v) / len(v)) if v else None}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--duration", type=int, default=300)
    ap.add_argument("--congest-at", type=int, default=40)
    ap.add_argument("--udp-mbps", type=float, default=14)
    ap.add_argument("--results", default=os.path.join(os.path.dirname(ENGINE_DIR), "results", "run"))
    ap.add_argument("--engine", default="/root/are_build/routing_engine")
    ap.add_argument("--analyze-only", action="store_true")
    ap.add_argument("--scenario", choices=["congestion", "loss", "interactive", "transient"],
                    default="congestion",
                    help="congestion: UDP flood over the narrow Dijkstra path at --congest-at; "
                         "loss: steady UDP stream, link s1-s2 gets --loss-pct loss at --congest-at; "
                         "interactive: steady UDP stream, faults are injected from the dashboard; "
                         "transient: UDP flood appears at --congest-at, lasts --congest-for seconds and "
                         "disappears (tests the swap away AND the recovery back to the faster path)")
    ap.add_argument("--congest-for", type=int, default=80,
                    help="transient scenario: how long the UDP flood lasts (s)")
    ap.add_argument("--loss-pct", type=float, default=15.0)
    ap.add_argument("--event-delay-ms", type=float, default=2.0,
                    help="one-way delay of s1-s2 after the loss event (configured value is 2 ms)")
    args = ap.parse_args()

    res = os.path.abspath(args.results)
    if args.analyze_only:
        return analyze(res)
    # SIGTERM / Ctrl+C (or the dashboard's Stop button): finish cleanly, keep the data
    signal.signal(signal.SIGTERM, lambda *_: STOP.update(flag=True))
    signal.signal(signal.SIGINT, lambda *_: STOP.update(flag=True))
    if os.path.exists(res):
        shutil.rmtree(res)
    os.makedirs(res)
    subprocess.run(["mn", "--clean"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.run(["pkill", "-f", "testbed.py"], stderr=subprocess.DEVNULL)

    ready = "/tmp/tb_ready"
    if os.path.exists(ready):
        os.remove(ready)
    tb_log = open(os.path.join(res, "testbed.log"), "w")
    tb = subprocess.Popen([sys.executable, os.path.join(ENGINE_DIR, "testbed", "testbed.py"),
                           "--topo", "mesh", "--api", "127.0.0.1:8080",
                           "--outdir", res, "--ready-file", ready],
                          stdout=tb_log, stderr=subprocess.STDOUT)
    timeline = []
    eng = None
    try:
        if not wait_file(ready, 90):
            print("testbed failed to start; see testbed.log"); return 2
        print("[run] testbed up", flush=True)
        topo = get("/topo")
        json.dump(topo, open(os.path.join(res, "topology.json"), "w"), indent=2)

        eng_log = open(os.path.join(res, "engine.stdout"), "w")
        t_engine = time.time()
        eng = subprocess.Popen([args.engine, os.path.join(ENGINE_DIR, "config", "engine_v3.json"),
                                "--duration", str(args.duration), "--results", res],
                               cwd=ENGINE_DIR, stdout=eng_log, stderr=subprocess.STDOUT)
        write_meta(res, args, t_engine, None, live=True)
        # wait for warm-up + baseline routing
        for _ in range(120):
            st = read_status(res)
            if st and st.get("active_path"):
                break
            if eng.poll() is not None:
                print("engine exited early; see engine.stdout"); return 3
            time.sleep(1)
        print("[run] engine running, baseline path", read_status(res).get("active_path"), flush=True)

        # user flows must end before the engine does, or iperf3 never writes its JSON
        user_dur = max(30, int(args.duration - (time.time() - t_engine) - 15))
        post("/traffic/start", {"src": "h1", "dst": "h2", "proto": "tcp", "rate_mbps": 2,
                                "duration": user_dur, "port": 5202, "tag": "tcp_h1_h2"})
        post("/traffic/start", {"src": "h1", "dst": "h3", "proto": "tcp", "rate_mbps": 1,
                                "duration": user_dur, "port": 5203, "tag": "tcp_h1_h3"})
        if args.scenario in ("loss", "interactive"):
            # a user stream that fits the narrow path, running from the start
            post("/traffic/start", {"src": "h1", "dst": "h2", "proto": "udp", "rate_mbps": args.udp_mbps,
                                    "duration": user_dur, "port": 5201, "tag": "udp_h1_h2"})
        t_cong = None
        while eng.poll() is None and not STOP["flag"]:
            el = time.time() - t_engine
            if args.scenario != "interactive" and t_cong is None and el >= args.congest_at:
                if args.scenario in ("congestion", "transient"):
                    # transient: the flood ends by itself, so iperf3 writes a complete JSON
                    dur = (args.congest_for if args.scenario == "transient"
                           else max(30, int(args.duration - el - 15)))
                    post("/traffic/start", {"src": "h1", "dst": "h2", "proto": "udp",
                                            "rate_mbps": args.udp_mbps, "duration": dur,
                                            "port": 5201, "tag": "udp_h1_h2"})
                    print(f"[run] congestion started at +{el:.0f}s: UDP {args.udp_mbps} Mb/s h1->h2"
                          + (f" for {dur}s" if args.scenario == "transient" else ""), flush=True)
                else:
                    for a, b in (("s1", "s2"), ("s2", "s1")):
                        post("/netem", {"a": a, "b": b, "delay_ms": args.event_delay_ms,
                                        "loss_pct": args.loss_pct})
                    print(f"[run] link s1-s2 degraded at +{el:.0f}s: {args.loss_pct}% loss, "
                          f"{args.event_delay_ms} ms delay each way", flush=True)
                t_cong = time.time()
            st = read_status(res)
            if st:
                ing = st.get("ingestion", {})
                timeline.append({"t": time.time(), "engine_t": st["t"], "phase": st["phase"],
                                 "active": st["active_algorithm"], "path": st["active_path"],
                                 "swaps": st["swaps"], "tournaments": st.get("tournaments"),
                                 "dwell_remaining_s": st.get("dwell_remaining_s"),
                                 "flow_mods": st.get("flow_mods"),
                                 "ingestion": {"lines": ing.get("lines"), "parsed": ing.get("parsed"),
                                               "peers": ing.get("peers", {})},
                                 "links": {l["link"]: {k: l.get(k) for k in (
                                     "delay_ms", "base_delay_ms", "jitter_ms", "loss", "util",
                                     "avail_bw_mbps", "w_link")}
                                           for l in st.get("links", [])}})
                if len(timeline) % 5 == 0:   # keep a fresh copy for the live dashboard
                    write_json_atomic(os.path.join(res, "timeline.json"), timeline)
            time.sleep(2)
        if eng.poll() is None:   # stop requested: let the engine finish its frame and exit
            print("[run] stop requested, stopping engine", flush=True)
            eng.send_signal(signal.SIGTERM)
            try:
                eng.wait(60)
            except subprocess.TimeoutExpired:
                eng.kill()
        print("[run] engine finished, exit", eng.returncode, flush=True)

        flows = {str(d): get(f"/stats/flow/{d}")[str(d)] for d in get("/stats/switches")}
        json.dump(flows, open(os.path.join(res, "flows_final.json"), "w"), indent=2)
        traffic = collect_traffic()
    finally:
        if eng and eng.poll() is None:
            eng.send_signal(signal.SIGTERM)
        tb.send_signal(signal.SIGTERM)
        try:
            tb.wait(30)
        except subprocess.TimeoutExpired:
            tb.kill()
        subprocess.run(["mn", "--clean"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    write_json_atomic(os.path.join(res, "timeline.json"), timeline)
    write_json_atomic(os.path.join(res, "traffic.json"), traffic)
    write_meta(res, args, t_engine, t_cong, live=False)
    return analyze(res)


STOP = {"flag": False}


def write_meta(res, args, t_engine, t_cong, live):
    write_json_atomic(os.path.join(res, "meta.json"),
                      {"engine_start": t_engine, "congestion_start": t_cong, "udp_mbps": args.udp_mbps,
                       "scenario": args.scenario, "loss_pct": args.loss_pct if args.scenario == "loss" else None,
                       "event_delay_ms": args.event_delay_ms if args.scenario == "loss" else None,
                       "congest_for": args.congest_for if args.scenario == "transient" else None,
                       "duration": args.duration, "live": live, "runner_pid": os.getpid()}, indent=2)


def analyze(res):
    meta = json.load(open(os.path.join(res, "meta.json")))
    traffic = json.load(open(os.path.join(res, "traffic.json")))
    t_engine, t_cong = meta["engine_start"], meta["congestion_start"]
    ev_file = os.path.join(res, "events.jsonl")
    if t_cong is None and os.path.exists(ev_file):
        # interactive run: the first fault injected from the dashboard is the event
        evs = [json.loads(l) for l in open(ev_file) if l.strip()]
        faults = [e for e in evs if e.get("action") in ("congest", "degrade")]
        if faults:
            t_cong = faults[0]["t"]
    tours = [json.loads(l) for l in open(os.path.join(res, "tournaments.jsonl")) if l.strip()]
    swaps = [t for t in tours if "swap" in t]

    udp, _ = udp_intervals(traffic.get("udp_h1_h2"))
    tcp = tcp_intervals(traffic.get("tcp_h1_h2"))
    t_clear = (t_cong + meta["congest_for"]) if (t_cong and meta.get("congest_for")) else None
    report = {"engine_start": t_engine, "congestion_start": t_cong, "congestion_end": t_clear,
              "scenario": meta.get("scenario", "congestion"), "loss_pct": meta.get("loss_pct"),
              "event_delay_ms": meta.get("event_delay_ms"),
              "udp_mbps": meta.get("udp_mbps"),
              "tournaments": len(tours), "swaps": [
                  {"t_engine": s["t"] + s.get("duration_s", 0), "from": s["swap"]["from"],
                   "to": s["swap"]["to"], "path": s["swap"]["path"], "C": s["swap"]["C"]} for s in swaps]}
    if swaps and t_cong:
        t_swap = t_engine + swaps[0]["t"] + swaps[0].get("duration_s", 0)
        t_end = max([r["t"] for r in udp] + [r["t"] for r in tcp] + [t_swap])
        report["user_traffic"] = {
            "udp_h1_h2_congested_before_swap": {
                "loss_pct": summarise(udp, "lost_pct", t_cong + 3, t_swap),
                "jitter_ms": summarise(udp, "jitter_ms", t_cong + 3, t_swap),
                "rx_mbps": summarise(udp, "mbps", t_cong + 3, t_swap)},
            "udp_h1_h2_after_swap": {
                "loss_pct": summarise(udp, "lost_pct", t_swap + 3, t_end + 1),
                "jitter_ms": summarise(udp, "jitter_ms", t_swap + 3, t_end + 1),
                "rx_mbps": summarise(udp, "mbps", t_swap + 3, t_end + 1)},
            "tcp_h1_h2_rtt_ms": {
                "idle": summarise(tcp, "rtt_ms", 0, t_cong),
                "congested_before_swap": summarise(tcp, "rtt_ms", t_cong + 3, t_swap),
                "after_swap": summarise(tcp, "rtt_ms", t_swap + 3, t_end + 1)}}
    elif t_cong:
        report["user_traffic"] = {"udp_h1_h2_whole_run": {
            "loss_pct": summarise(udp, "lost_pct", t_cong + 3, 1e12),
            "rx_mbps": summarise(udp, "mbps", t_cong + 3, 1e12)},
            "note": "no swap happened"}
    if t_clear:
        # recovery check (transient scenario): did the engine come back after the flood ended?
        later = [s for s in swaps if t_engine + s["t"] + s.get("duration_s", 0) > t_clear]
        report["recovery"] = {
            "congestion_ended_at_engine_s": t_clear - t_engine,
            "swaps_after_congestion_ended": [
                {"t_engine": s["t"] + s.get("duration_s", 0), "from": s["swap"]["from"],
                 "to": s["swap"]["to"], "path": s["swap"]["path"], "C": s["swap"]["C"],
                 "trigger": s.get("trigger")} for s in later],
            "recovered": bool(later),
            "seconds_to_recover": (t_engine + later[0]["t"] + later[0].get("duration_s", 0) - t_clear)
            if later else None}
    report["udp_intervals"] = udp
    report["tcp_intervals"] = tcp
    json.dump(report, open(os.path.join(res, "report.json"), "w"), indent=2)
    print(json.dumps({k: v for k, v in report.items() if k not in ("udp_intervals", "tcp_intervals")}, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
End-to-end check of the dashboard against a real interactive run (root, WSL).
Drives the dashboard API exactly like the browser buttons do and records what
the API returned. Writes results/<run>/selftest.json and prints a summary.

    python3 dashboard/selftest.py [run_name]
"""
import json
import os
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.dirname(HERE)
RESULTS = os.path.join(os.path.dirname(ENGINE), "results")
DASH = "http://127.0.0.1:8090"
RUN = sys.argv[1] if len(sys.argv) > 1 else "interactive_selftest"


def get(p):
    with urllib.request.urlopen(DASH + p, timeout=10) as r:
        return json.load(r)


def ctl(action, **kw):
    body = dict(action=action, **kw)
    req = urllib.request.Request(DASH + f"/api/control/{RUN}", data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json",
                                          "X-ARE-Token": get("/api/token")["token"]}, method="POST")
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return json.load(r)
    except urllib.error.HTTPError as e:
        return {"error": e.read().decode()}


def main():
    log = {"checks": {}, "samples": []}
    page = urllib.request.urlopen(DASH + "/", timeout=5).read()
    log["checks"]["index_html_bytes"] = len(page)
    runner = subprocess.Popen([sys.executable, "-u", os.path.join(ENGINE, "testbed", "run_experiment.py"),
                               "--scenario", "interactive", "--udp-mbps", "6", "--duration", "900",
                               "--results", os.path.join(RESULTS, RUN)],
                              cwd=ENGINE, stdout=open(f"/tmp/{RUN}.runner.log", "w"), stderr=subprocess.STDOUT)
    t0 = time.time()
    # wait until the dashboard reports the run as live with a baseline path
    while time.time() - t0 < 150:
        try:
            runs = {r["name"]: r for r in get("/api/runs")}
            if runs.get(RUN, {}).get("live"):
                st = get(f"/api/live/{RUN}").get("status") or {}
                if st.get("active_path"):
                    break
        except Exception:
            pass
        time.sleep(2)
    log["checks"]["live_detected_after_s"] = round(time.time() - t0, 1)

    plan = [(15, "congest", {"rate_mbps": 14}),
            (110, "stop_congest", {}),
            (125, "degrade", {"link": "s1-s3", "loss_pct": 20, "delay_ms": 5}),
            (215, "repair", {"link": "s1-s3"}),
            (225, "tournament", {}),
            (300, "stop", {})]
    start = time.time()
    seen_cls, campaign_seen, tours = set(), 0, 0
    while runner.poll() is None and time.time() - start < 420:
        el = time.time() - start
        while plan and el >= plan[0][0]:
            _, act, kw = plan.pop(0)
            r = ctl(act, **kw)
            log["samples"].append({"t": round(el, 1), "control": act, "reply": r})
            print(f"[selftest] +{el:5.1f}s {act}: {'ok' if 'error' not in r else r['error']}", flush=True)
        try:
            d = get(f"/api/live/{RUN}?since=0")
        except Exception as e:
            d = {"error": str(e)}
        st = d.get("status") or {}
        fl = d.get("flows") or {}
        for r in fl.get("rates", []):
            seen_cls.add(r["cls"])
        if st.get("campaign", {}).get("arms"):
            campaign_seen += 1
        tours = len(d.get("tournaments", []))
        log["samples"].append({"t": round(el, 1), "phase": st.get("phase"), "active": st.get("active_algorithm"),
                               "path": st.get("active_path"), "flows_ok": fl.get("ok"),
                               "rate_classes": sorted({r["cls"] for r in fl.get("rates", [])}),
                               "n_rates": len(fl.get("rates", [])), "tournaments": tours,
                               "campaign_round": (st.get("campaign") or {}).get("current", {}).get("round")})
        time.sleep(2)
    runner.wait(timeout=180)
    final = get(f"/api/run/{RUN}")
    log["checks"].update({
        "runner_exit": runner.returncode,
        "rate_classes_seen": sorted(seen_cls),
        "campaign_samples": campaign_seen,
        "tournaments": len(final["tournaments"]),
        "swaps": [(t["id"], t["swap"]["from"], t["swap"]["to"], t["swap"]["path"]) for t in final["tournaments"] if "swap" in t],
        "triggers": [t["trigger"] for t in final["tournaments"]],
        "events_logged": [e["action"] for e in final["events"]],
        "live_after_stop": final["live"],
        "timeline_points": len(final["timeline"]),
        "report_present": final["report"] is not None,
    })
    json.dump(log, open(os.path.join(RESULTS, RUN, "selftest.json"), "w"), indent=2)
    print(json.dumps(log["checks"], indent=2))


if __name__ == "__main__":
    main()

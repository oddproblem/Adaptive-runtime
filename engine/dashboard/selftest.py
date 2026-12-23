#!/usr/bin/env python3
"""
End-to-end check of the dashboard against a real interactive run (root, WSL).
Drives the dashboard API exactly like the browser buttons do and records what
the API returned. Writes results/<run>/selftest.json and prints a summary.

    python3 dashboard/selftest.py [run_name]

Without root or Mininet, check the server, the pages and the recorded runs only:

    python3 dashboard/selftest.py --recorded
"""
import json
import os
import re
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.dirname(HERE)
RESULTS = os.path.join(os.path.dirname(ENGINE), "results")
DASH = "http://127.0.0.1:8090"
RUN = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else "interactive_selftest"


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


def fetch(url, data=None, headers=None):
    """(status, content type, body) without raising on an HTTP error."""
    try:
        with urllib.request.urlopen(urllib.request.Request(url, data=data, headers=headers or {}), timeout=10) as r:
            return r.status, r.headers.get("Content-Type", ""), r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get("Content-Type", ""), e.read()


def recorded():
    """Checks that need no testbed: a private server on a free port, read-only requests."""
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    base, failed = f"http://127.0.0.1:{port}", []

    def check(name, ok):
        print(("ok    " if ok else "FAIL  ") + name)
        if not ok:
            failed.append(name)

    srv = subprocess.Popen([sys.executable, os.path.join(HERE, "server.py"), "--port", str(port)],
                           stdout=subprocess.DEVNULL)
    try:
        for _ in range(50):
            try:
                fetch(base + "/api/token")
                break
            except OSError:
                time.sleep(0.1)
        for page in ("/", "/live"):
            code, ctype, body = fetch(base + page)
            html = body.decode()
            check(f"{page} is served as HTML", code == 200 and ctype.startswith("text/html"))
            check(f"{page} loads nothing from another host", not re.search(r"""(?:src|href)=["'](?:https?:)?//""", html))
            assets = re.findall(r"""(?:src|href)=["'](/assets/[^"']+)""", html)
            check(f"{page} finds its {len(assets)} assets", bool(assets) and all(fetch(base + a)[0] == 200 for a in assets))
        code, _, css = fetch(base + "/assets/common.css")
        fonts = re.findall(r"url\((/assets/[^)]+)\)", css.decode())
        check("the stylesheet's font is served", bool(fonts) and all(fetch(base + f)[:2] == (200, "font/woff2") for f in fonts))
        check("other files are not served", all(fetch(base + p)[0] == 404 for p in (
            "/assets/../server.py", "/assets/%2e%2e/server.py", "/assets/", "/server.py", "/api/run/..")))

        runs = json.loads(fetch(base + "/api/runs")[2])
        check("recorded runs are listed", {"congestion", "loss"} <= {r["name"] for r in runs})
        for name in ("congestion", "loss"):
            d = json.loads(fetch(f"{base}/api/run/{name}")[2])
            check(f"{name}: is a recording, with every field the page reads", d["live"] is False and all(
                d[k] for k in ("meta", "topology", "report", "timeline", "tournaments", "status")))
            swap = next(t for t in d["tournaments"] if "swap" in t)
            end = swap["t"] + swap["duration_s"]
            check(f"{name}: the move time agrees with the report", abs(end - d["report"]["swaps"][0]["t_engine"]) < 0.5)
            path_at = [e["path"] for e in d["timeline"] if e["engine_t"] > end + 3]
            check(f"{name}: the timeline follows the new path after the move", all(p == swap["swap"]["path"] for p in path_at))
            t0, after = d["meta"]["engine_start"], d["report"]["user_traffic"]["udp_h1_h2_after_swap"]["loss_pct"]
            rows = [x["lost_pct"] for x in d["report"]["udp_intervals"] if x["t"] - t0 > end + 2]
            check(f"{name}: the average loss after the move matches the per-second data",
                  abs(sum(rows) / len(rows) - after["mean"]) < 0.05)
            live = json.loads(fetch(f"{base}/api/live/{name}?since=1")[2])
            check(f"{name}: ?since=1 skips the first tournament", len(live["tournaments"]) == len(d["tournaments"]) - 1)

        token = json.loads(fetch(base + "/api/token")[2])["token"]
        js, url, body = {"Content-Type": "application/json"}, base + "/api/control/congestion", b'{"action": "stop"}'
        check("a control request without the token is refused", fetch(url, body, js)[0] == 403)
        check("a control request from another origin is refused", fetch(url, body, {
            **js, "X-ARE-Token": token, "Origin": "http://example.com"})[0] == 403)
        check("a request for another host name is refused", fetch(base + "/", headers={"Host": "example.com"})[0] == 403)
        code, _, reply = fetch(url, body, {**js, "X-ARE-Token": token})
        check("a recording cannot be controlled", code == 400 and b"not live" in reply)
    finally:
        srv.terminate()
        srv.wait()
    print(f"{len(failed)} failed" if failed else "all passed")
    return 1 if failed else 0


if __name__ == "__main__":
    if "--recorded" in sys.argv[1:]:
        sys.exit(recorded())
    main()

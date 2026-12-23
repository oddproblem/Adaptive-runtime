#!/usr/bin/env python3
"""
Live dashboard server for the V3 testbed (standard library only).

Serves dashboard/index.html and a small JSON API. Everything shown comes from
files the engine and runner write (status.json, tournaments.jsonl, ...) and
from the testbed controller's real OpenFlow counters; nothing is generated.

  GET  /                          the testbed page
  GET  /live                      the page for this computer's own traffic
  GET  /assets/<file>             shared stylesheet, script and font (fixed list)
  GET  /api/config                engine config (thresholds, weights)
  GET  /api/runs                  runs in results/, with live/finished state
  GET  /api/run/<name>            static data: meta, topology, report, timeline, events
  GET  /api/live/<name>?since=N   status.json, tournaments after index N,
                                  per-link packet rates from flow counters,
                                  user flows and manual shaping state
  POST /api/control/<name>        {action: congest|stop_congest|degrade|repair|tournament|stop}

Run (root, inside WSL):  python3 server.py --port 8090
Binds to 127.0.0.1 only; WSL2 forwards it to http://localhost:8090 on Windows.
"""

import argparse
import json
import os
import re
import secrets
import signal
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.dirname(HERE)
RESULTS = os.path.join(os.path.dirname(ENGINE), "results")
CONFIG = os.path.join(ENGINE, "config", "engine_v3.json")
LIVE_CONFIG = os.path.join(ENGINE, "config", "live.json")
TESTBED = "http://127.0.0.1:8080"
ASSETS = {"common.css": "text/css; charset=utf-8", "common.js": "text/javascript; charset=utf-8",
          "overpass.woff2": "font/woff2"}
NAME_RE = re.compile(r"^[A-Za-z0-9_-]{1,64}$")

COOKIE_CLASS = {0x10: "monitor", 0x20: "user", 0x30: "user", 0x31: "user"}


def cookie_class(c):
    if 0x40 <= c < 0x50:
        return "probe"
    return COOKIE_CLASS.get(c, "other")


def read_json(path, default=None):
    try:
        with open(path) as f:
            return json.load(f)
    except Exception:
        return default


def read_jsonl(path, start=0):
    out = []
    try:
        with open(path) as f:
            for i, line in enumerate(f):
                if i >= start and line.strip():
                    try:
                        out.append(json.loads(line))
                    except ValueError:
                        break    # a line still being written
    except FileNotFoundError:
        pass
    return out


def tb_get(path, timeout=3):
    with urllib.request.urlopen(TESTBED + path, timeout=timeout) as r:
        return json.load(r)


def tb_post(path, body, timeout=20):
    req = urllib.request.Request(TESTBED + path, data=json.dumps(body).encode(),
                                 headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.load(r)


def pid_alive(pid):
    try:
        os.kill(int(pid), 0)
        return True
    except Exception:
        return False


def run_state(name):
    d = os.path.join(RESULTS, name)
    meta = read_json(os.path.join(d, "meta.json"), {}) or {}
    st_path = os.path.join(d, "status.json")
    fresh = os.path.exists(st_path) and time.time() - os.path.getmtime(st_path) < 15
    live = bool(meta.get("live")) and pid_alive(meta.get("runner_pid", -1)) and fresh
    return meta, live


class FlowRates:
    """Packet/byte rates per directed link and traffic class, from the real
    OpenFlow flow counters (delta between two polls)."""

    def __init__(self):
        self.prev = {}
        self.lock = threading.Lock()
        self.cache = (0.0, None)

    def compute(self, topo):
        with self.lock:
            now = time.time()
            if self.cache[1] is not None and now - self.cache[0] < 0.8:
                return self.cache[1]
            port_to = {}
            for l in topo.get("links", []):
                port_to[(l["a"], int(l["port_a"]))] = l["b"]
                port_to[(l["b"], int(l["port_b"]))] = l["a"]
            agg = {}
            try:
                switches = tb_get("/stats/switches")
                for dpid in switches:
                    flows = tb_get(f"/stats/flow/{dpid}").get(str(dpid), [])
                    sw = f"s{dpid}"
                    for fl in flows:
                        m = re.search(r"output:(\d+)", fl.get("actions", ""))
                        if not m:
                            continue
                        nxt = port_to.get((sw, int(m.group(1))))
                        if not nxt:
                            continue
                        key = (sw, fl["cookie"], fl.get("priority"), fl.get("match"), fl["actions"])
                        pk, by = fl["packet_count"], fl["byte_count"]
                        old = self.prev.get(key)
                        self.prev[key] = (now, pk, by)
                        if not old or now - old[0] <= 0 or pk < old[1]:
                            continue
                        dt = now - old[0]
                        cls = cookie_class(fl["cookie"])
                        k = (sw, nxt, cls)
                        a = agg.setdefault(k, [0.0, 0.0])
                        a[0] += (pk - old[1]) / dt
                        a[1] += (by - old[2]) * 8 / dt
            except Exception as e:
                res = {"ok": False, "error": str(e), "rates": []}
                self.cache = (now, res)
                return res
            rates = [{"from": k[0], "to": k[1], "cls": k[2], "pps": round(v[0], 1),
                      "mbps": round(v[1] / 1e6, 3)} for k, v in agg.items() if v[0] > 0]
            res = {"ok": True, "rates": rates, "t": now}
            self.cache = (now, res)
            return res


RATES = FlowRates()


def log_event(name, action, params):
    d = os.path.join(RESULTS, name)
    st = read_json(os.path.join(d, "status.json"), {}) or {}
    ev = {"t": time.time(), "engine_t": st.get("t"), "action": action, "params": params}
    with open(os.path.join(d, "events.jsonl"), "a") as f:
        f.write(json.dumps(ev) + "\n")
    return ev


IP_RE = re.compile(r"^[0-9A-Fa-f:.]{2,45}$")
RUNNER_MARKERS = ("run_experiment.py", "live_engine")   # what a run's process must be


def stop_run(meta):
    """SIGTERM the run's process, but only if that pid really is a runner of ours:
    meta.json is a plain file, so a stale or edited pid must never be signalled."""
    pid = int(meta["runner_pid"])
    if pid <= 1:
        raise ValueError("invalid runner pid")
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            cmd = f.read().replace(b"\0", b" ").decode(errors="replace")
    except OSError:
        raise ValueError("runner process no longer exists")
    if not any(m in cmd for m in RUNNER_MARKERS):
        raise ValueError(f"pid {pid} is not an engine runner; not signalled")
    os.kill(pid, signal.SIGTERM)


TOKEN = secrets.token_urlsafe(32)   # per server start; handed only to same-origin pages
PORT = 8090


def control(name, body):
    meta, live = run_state(name)
    if not live:
        raise ValueError("run is not live")
    action = body.get("action")
    if meta.get("scenario") == "live":
        # real network: nothing to inject, the engine never reroutes the PC
        if action == "tournament":
            dst = str(body.get("dst", "") or "")
            if dst and not IP_RE.match(dst):
                raise ValueError("bad destination")
            with open(os.path.join(RESULTS, name, "request_tournament"), "w") as f:
                f.write(dst)
            params = {"dst": dst}
        elif action == "stop":
            stop_run(meta)
            params = {}
        else:
            raise ValueError(f"action {action} is not available in live mode")
        return log_event(name, action, params)
    topo = read_json(os.path.join(RESULTS, name, "topology.json"), {}) or {}
    links = {f"{l['a']}-{l['b']}": l.get("cfg", {}) for l in topo.get("links", [])
             if l["a"].startswith("s") and l["b"].startswith("s")}

    def num(key, lo, hi, default):
        v = float(body.get(key, default))
        if not lo <= v <= hi:
            raise ValueError(f"{key} must be in [{lo}, {hi}]")
        return v

    if action == "congest":
        rate = num("rate_mbps", 1, 90, 14)
        flows = tb_get("/traffic/list")
        n = 1 + sum(1 for f in flows if f["tag"].startswith("burst"))
        res = tb_post("/traffic/start", {"src": "h1", "dst": "h2", "proto": "udp", "rate_mbps": rate,
                                         "duration": 3600, "port": 5210 + n, "tag": f"burst{n}"})
        params = {"rate_mbps": rate, "tag": res.get("tag")}
    elif action == "stop_congest":
        stopped = []
        for f in tb_get("/traffic/list"):
            if f["tag"].startswith("burst") and f["running"]:
                stopped += tb_post("/traffic/stop", {"tag": f["tag"]}).get("stopped", [])
        params = {"stopped": stopped}
    elif action in ("degrade", "repair"):
        link = str(body.get("link", ""))
        if link not in links:
            raise ValueError(f"unknown link {link}")
        a, b = link.split("-")
        if action == "degrade":
            loss = num("loss_pct", 0, 60, 15)
            # delay_ms is EXTRA delay on top of the link's configured delay
            extra = num("delay_ms", 0, 200, 0)
            delay = float(links[link].get("delay_ms", 0) or 0) + extra
            for x, y in ((a, b), (b, a)):
                tb_post("/netem", {"a": x, "b": y, "loss_pct": loss, "delay_ms": delay})
            params = {"link": link, "loss_pct": loss, "extra_delay_ms": extra, "delay_ms": delay}
        else:
            for x, y in ((a, b), (b, a)):
                tb_post("/netem", {"a": x, "b": y, "restore": True})
            params = {"link": link}
    elif action == "tournament":
        open(os.path.join(RESULTS, name, "request_tournament"), "w").close()
        params = {}
    elif action == "stop":
        stop_run(meta)
        params = {}
    else:
        raise ValueError(f"unknown action {action}")
    return log_event(name, action, params)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, obj, ctype="application/json"):
        body = obj if isinstance(obj, bytes) else json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def _host_ok(self):
        # DNS-rebinding defence: only requests addressed to this loopback server
        return self.headers.get("Host", "") in (f"localhost:{PORT}", f"127.0.0.1:{PORT}", "localhost", "127.0.0.1")

    def do_GET(self):
        try:
            if not self._host_ok():
                return self._send(403, {"error": "bad Host header"})
            u = urlparse(self.path)
            p = u.path
            if p == "/api/token":
                # a page on another origin cannot read this response (no CORS headers are sent)
                return self._send(200, {"token": TOKEN})
            if p in ("/", "/index.html"):
                with open(os.path.join(HERE, "index.html"), "rb") as f:
                    return self._send(200, f.read(), "text/html; charset=utf-8")
            if p in ("/live", "/live.html"):
                with open(os.path.join(HERE, "live.html"), "rb") as f:
                    return self._send(200, f.read(), "text/html; charset=utf-8")
            if p.startswith("/assets/") and p[len("/assets/"):] in ASSETS:
                name = p[len("/assets/"):]
                with open(os.path.join(HERE, "assets", name), "rb") as f:
                    return self._send(200, f.read(), ASSETS[name])
            if p == "/api/config":
                live_cfg = parse_qs(u.query).get("mode", [""])[0] == "live"
                return self._send(200, read_json(LIVE_CONFIG if live_cfg else CONFIG, {}))
            if p == "/api/runs":
                runs = []
                if os.path.isdir(RESULTS):
                    for n in sorted(os.listdir(RESULTS)):
                        d = os.path.join(RESULTS, n)
                        if not (NAME_RE.match(n) and os.path.isdir(d)
                                and os.path.exists(os.path.join(d, "topology.json"))):
                            continue
                        meta, live = run_state(n)
                        runs.append({"name": n, "scenario": meta.get("scenario"), "live": live,
                                     "engine_start": meta.get("engine_start"),
                                     "mtime": os.path.getmtime(d)})
                return self._send(200, runs)
            m = re.fullmatch(r"/api/run/([^/]+)", p)
            if m and NAME_RE.match(m.group(1)):
                d = os.path.join(RESULTS, m.group(1))
                meta, live = run_state(m.group(1))
                return self._send(200, {
                    "name": m.group(1), "live": live, "meta": meta,
                    "topology": read_json(os.path.join(d, "topology.json")),
                    "report": read_json(os.path.join(d, "report.json")),
                    "timeline": read_json(os.path.join(d, "timeline.json"), []),
                    "timeline_live": read_jsonl(os.path.join(d, "timeline.jsonl")),
                    "events": read_jsonl(os.path.join(d, "events.jsonl")),
                    "tournaments": read_jsonl(os.path.join(d, "tournaments.jsonl")),
                    "status": read_json(os.path.join(d, "status.json"))})
            m = re.fullmatch(r"/api/live/([^/]+)", p)
            if m and NAME_RE.match(m.group(1)):
                name = m.group(1)
                d = os.path.join(RESULTS, name)
                q = parse_qs(u.query)
                since = int(q.get("since", ["0"])[0])
                meta, live = run_state(name)
                out = {"live": live, "status": read_json(os.path.join(d, "status.json")),
                       "tournaments": read_jsonl(os.path.join(d, "tournaments.jsonl"), since),
                       "events": read_jsonl(os.path.join(d, "events.jsonl"))}
                if meta.get("scenario") == "live":
                    out["timeline_live"] = read_jsonl(os.path.join(d, "timeline.jsonl"),
                                                      int(q.get("tl", ["0"])[0]))
                elif live:
                    topo = read_json(os.path.join(d, "topology.json"), {}) or {}
                    out["flows"] = RATES.compute(topo)
                    try:
                        out["traffic"] = tb_get("/traffic/list")
                        out["netem"] = tb_get("/netem/state")
                    except Exception:
                        out["traffic"], out["netem"] = [], {}
                return self._send(200, out)
            return self._send(404, {"error": "not found"})
        except Exception as e:
            return self._send(500, {"error": str(e)})

    def do_POST(self):
        try:
            m = re.fullmatch(r"/api/control/([^/]+)", urlparse(self.path).path)
            if not (m and NAME_RE.match(m.group(1))):
                return self._send(404, {"error": "not found"})
            # CSRF / cross-site POST defences, in order of strength:
            if not self._host_ok():
                return self._send(403, {"error": "bad Host header"})
            origin = self.headers.get("Origin")
            if origin and origin not in (f"http://localhost:{PORT}", f"http://127.0.0.1:{PORT}"):
                return self._send(403, {"error": "cross-origin request refused"})
            # application/json forces a CORS preflight on cross-site pages, which this server never grants
            if self.headers.get("Content-Type", "").split(";")[0].strip().lower() != "application/json":
                return self._send(415, {"error": "Content-Type must be application/json"})
            if not secrets.compare_digest(self.headers.get("X-ARE-Token", ""), TOKEN):
                return self._send(403, {"error": "missing or wrong X-ARE-Token (reload the page)"})
            n = int(self.headers.get("Content-Length", 0))
            if n <= 0 or n > 4096:
                return self._send(413, {"error": "body must be 1..4096 bytes"})
            body = json.loads(self.rfile.read(n))
            if not isinstance(body, dict):
                return self._send(400, {"error": "body must be a JSON object"})
            return self._send(200, control(m.group(1), body))
        except urllib.error.URLError as e:
            return self._send(502, {"error": f"testbed unreachable: {e}"})
        except Exception as e:
            return self._send(400, {"error": str(e)})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8090)
    args = ap.parse_args()
    global PORT
    PORT = args.port
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"[dashboard] http://localhost:{args.port}  (results: {RESULTS})", flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()

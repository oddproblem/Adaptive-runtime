#!/usr/bin/env python3
"""
Real Mininet testbed + Ryu-compatible OpenFlow REST controller  (V3).

One root process that
  * builds a Mininet topology with redundant paths and real TCLink shaping
    (htb bandwidth + netem delay/loss, bounded queues so congestion is real),
  * attaches a monitor host m<k> to every switch s<k> (1 Gb/s, 0 ms) so the
    engine can measure each switch-switch link with real ICMP,
  * runs every OVS switch in OpenFlow 1.3, fail-mode secure: no flooding, no
    loops, nothing is forwarded until a flow-mod installs it,
  * exposes a REST API in Ryu ofctl_rest format. It is the SDN controller in
    the architecture: it receives flow rules and pushes them to the switches
    over OpenFlow (ovs-ofctl speaks OpenFlow 1.3 to each switch).

Ryu-compatible endpoints
  GET  /stats/switches
  GET  /stats/port/<dpid>        tx/rx bytes, packets, drops per port number
  GET  /stats/flow/<dpid>        installed flows with packet/byte counters
  POST /stats/flowentry/add      {dpid,cookie,priority,match,actions[]}
  POST /stats/flowentry/delete   {dpid,cookie,cookie_mask} or {dpid,match}
Testbed endpoints
  GET  /topo                     nodes, links (+ports, configured values), hosts (+ip,mac,pid)
  POST /traffic/start            {src,dst,proto:tcp|udp,rate_mbps,duration,port,tag}
  GET  /traffic/results          iperf3 JSON results collected so far
  POST /netem                    {a,b,delay_ms,loss_pct,jitter_ms} live re-shape (a's egress)
"""

import argparse
import json
import os
import re
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from mininet.link import TCLink
from mininet.log import setLogLevel
from mininet.net import Mininet
from mininet.node import OVSSwitch
from mininet.topo import Topo

# ---------------------------------------------------------------------------
# Topology. Link tuples: (a, b, bw Mb/s, delay ms, loss %)
#
#   h1 - s1                                    s6 - h2
#         \__ s2 (10 Mb/s, 2+2 ms) ___________/        path A: fast, narrow
#         \__ s3 (100 Mb/s, 5+5 ms) __________/        path B: slower, wide
#         \__ s4 -- s5 (100 Mb/s, 7+7+7 ms) __/        path C: slowest, wide
#   cross links s2-s3, s3-s5 add alternative loop-free routes.
#   h3 hangs off s3 as a second user destination.
# ---------------------------------------------------------------------------
TOPOS = {
    "mesh": {
        "hosts": {"h1": "s1", "h2": "s6", "h3": "s3"},
        "links": [
            ("s1", "s2", 10, 2, 0), ("s2", "s6", 10, 2, 0),
            ("s1", "s3", 100, 5, 0), ("s3", "s6", 100, 5, 0),
            ("s1", "s4", 100, 7, 0), ("s4", "s5", 100, 7, 0), ("s5", "s6", 100, 7, 0),
            ("s2", "s3", 50, 3, 0), ("s3", "s5", 50, 4, 0),
        ],
    },
    "diamond": {
        "hosts": {"h1": "s1", "h2": "s4"},
        "links": [
            ("s1", "s2", 50, 5, 0), ("s2", "s4", 50, 5, 0),
            ("s1", "s3", 8, 20, 4), ("s3", "s4", 8, 20, 4),
        ],
    },
}
HOST_LINK = dict(bw=1000, delay="0ms")
QUEUE = 60   # packets per egress queue: bounded buffer -> real queueing + drops


class Testbed:
    def __init__(self, spec, outdir):
        self.spec = spec
        self.outdir = outdir
        self.net = None
        self.port = {}       # (node, neighbour) -> port number on node
        self.cfg = {}        # frozenset{a,b} -> dict
        self.hosts = {}      # name -> {ip, mac, switch}
        self.lock = threading.Lock()
        self.traffic = []    # [{tag, src, dst, proto, file, proc}]
        self.netem_state = {}  # "a->b" -> last manual shaping change

    def build(self):
        topo = Topo()
        sw = sorted({n for l in self.spec["links"] for n in l[:2]}, key=lambda s: int(s[1:]))
        for s in sw:
            topo.addSwitch(s, dpid="%016x" % int(s[1:]), protocols="OpenFlow13")
        k = 1
        for h, s in self.spec["hosts"].items():
            ip, mac = f"10.0.0.{int(h[1:])}", "00:00:00:00:00:%02x" % int(h[1:])
            topo.addHost(h, ip=ip + "/8", mac=mac)
            topo.addLink(h, s, cls=TCLink, **HOST_LINK)
            self.hosts[h] = {"ip": ip, "mac": mac, "switch": s}
        for s in sw:   # monitor host per switch
            m = "m" + s[1:]
            ip, mac = f"10.0.1.{int(s[1:])}", "00:00:00:00:01:%02x" % int(s[1:])
            topo.addHost(m, ip=ip + "/8", mac=mac)
            topo.addLink(m, s, cls=TCLink, **HOST_LINK)
            self.hosts[m] = {"ip": ip, "mac": mac, "switch": s}
        for a, b, bw, d, loss in self.spec["links"]:
            opts = dict(bw=bw, delay=f"{d}ms", max_queue_size=QUEUE)
            if loss:
                opts["loss"] = loss
            topo.addLink(a, b, cls=TCLink, **opts)
            self.cfg[frozenset((a, b))] = {"bw": bw, "delay_ms": d, "loss_pct": loss}

        self.net = Mininet(topo=topo, switch=OVSSwitch, controller=None, link=TCLink,
                           autoSetMacs=False, autoStaticArp=False)
        self.net.start()
        for s in sw:
            node = self.net.get(s)
            node.cmd(f"ovs-vsctl set bridge {s} protocols=OpenFlow13")
            node.cmd(f"ovs-vsctl set-fail-mode {s} secure")
            node.cmd(f"ovs-ofctl -O OpenFlow13 del-flows {s}")
        for link in self.net.links:
            n1, n2 = link.intf1.node, link.intf2.node
            self.port[(n1.name, n2.name)] = n1.ports[link.intf1]
            self.port[(n2.name, n1.name)] = n2.ports[link.intf2]
        # static ARP everywhere: no broadcast ever enters the loops
        names = list(self.hosts)
        for h in names:
            node = self.net.get(h)
            node.cmd("sysctl -qw net.ipv6.conf.all.disable_ipv6=1")
            for o in names:
                if o != h:
                    node.cmd(f"arp -s {self.hosts[o]['ip']} {self.hosts[o]['mac']}")
        print(f"[testbed] up: {len(sw)} switches, {len(self.spec['hosts'])} user hosts, "
              f"{len(sw)} monitor hosts, {len(self.spec['links'])} switch links", flush=True)

    # ---- OpenFlow --------------------------------------------------------
    @staticmethod
    def _match(m):
        parts = []
        if m.get("ip_proto") == 1:
            parts.append("icmp")
        elif m.get("eth_type") in (2048, 0x0800) or any(k in m for k in ("ipv4_src", "ipv4_dst")):
            parts.append("ip")
        if "in_port" in m:
            parts.append(f"in_port={int(m['in_port'])}")
        for k, f in (("ipv4_src", "nw_src"), ("ipv4_dst", "nw_dst"),
                     ("eth_src", "dl_src"), ("eth_dst", "dl_dst")):
            if k in m:
                v = str(m[k])
                if not re.fullmatch(r"[0-9a-fA-F:./]+", v):
                    raise ValueError(f"bad {k}")
                parts.append(f"{f}={v}")
        return parts

    def _sw(self, dpid):
        name = f"s{int(dpid)}"
        return self.net.get(name)

    def flow_add(self, b):
        sw = self._sw(b["dpid"])
        parts = [f"cookie={int(b.get('cookie', 0))}", f"priority={int(b.get('priority', 100))}"]
        parts += self._match(b.get("match", {}))
        acts = []
        for a in b.get("actions", []):
            t = a.get("type")
            if t == "DEC_NW_TTL":
                acts.append("dec_ttl")
            elif t == "OUTPUT":
                acts.append(f"output:{int(a['port'])}")
            else:
                raise ValueError(f"unsupported action {t}")
        flow = ",".join(parts) + ",actions=" + (",".join(acts) or "drop")
        with self.lock:
            out = sw.cmd(f"ovs-ofctl -O OpenFlow13 add-flow {sw.name} '{flow}'")
        if out.strip():
            raise RuntimeError(out.strip())

    def flow_delete(self, b, strict=False):
        """Ryu ofctl_rest semantics: /delete removes every flow matching the given
        fields (cookie/match are filters); /delete_strict removes only the flow whose
        match AND priority are identical (plus the cookie, if given)."""
        sw = self._sw(b["dpid"])
        parts = []
        if "cookie" in b:
            parts.append(f"cookie={int(b['cookie'])}/{int(b.get('cookie_mask', -1))}")
        if strict:
            if "priority" not in b:
                raise ValueError("delete_strict needs an explicit priority")
            parts.append(f"priority={int(b['priority'])}")
        if b.get("match"):
            parts += self._match(b["match"])
        elif "cookie" not in b and not strict:
            parts = []                      # no filter: delete everything (OpenFlow semantics)
        spec = ",".join(parts)
        flag = "--strict " if strict else ""
        with self.lock:
            out = sw.cmd(f"ovs-ofctl -O OpenFlow13 {flag}del-flows {sw.name} {repr(spec) if spec else ''}")
        if out.strip():
            raise RuntimeError(out.strip())

    def port_stats(self, dpid):
        sw = self._sw(dpid)
        with self.lock:
            raw = sw.cmd(f"ovs-ofctl --no-names -O OpenFlow13 dump-ports {sw.name}")
        stats, cur = {}, None
        for line in raw.splitlines():
            m = re.search(r"port\s+(\w+):\s*rx pkts=(\d+), bytes=(\d+), drop=(\d+)", line)
            if m:
                cur = m.group(1)
                stats[cur] = {"rx_packets": int(m.group(2)), "rx_bytes": int(m.group(3)),
                              "rx_dropped": int(m.group(4))}
                continue
            m = re.search(r"tx pkts=(\d+), bytes=(\d+), drop=(\d+)", line)
            if m and cur:
                stats[cur].update({"tx_packets": int(m.group(1)), "tx_bytes": int(m.group(2)),
                                   "tx_dropped": int(m.group(3))})
        return stats

    def flow_stats(self, dpid):
        sw = self._sw(dpid)
        with self.lock:
            raw = sw.cmd(f"ovs-ofctl --no-names -O OpenFlow13 dump-flows {sw.name}")
        flows = []
        for line in raw.splitlines():
            m = re.search(r"cookie=(0x[0-9a-f]+).*n_packets=(\d+), n_bytes=(\d+), priority=(\d+),?(\S*) actions=(\S+)", line)
            if m:
                flows.append({"cookie": int(m.group(1), 16), "packet_count": int(m.group(2)),
                              "byte_count": int(m.group(3)), "priority": int(m.group(4)),
                              "match": m.group(5), "actions": m.group(6)})
        return flows

    # ---- traffic + shaping ------------------------------------------------
    def traffic_start(self, b):
        src, dst = self.net.get(b["src"]), self.net.get(b["dst"])
        port = int(b.get("port", 5201))
        dur = int(b.get("duration", 60))
        rate = float(b.get("rate_mbps", 1))
        proto = b.get("proto", "tcp")
        tag = re.sub(r"[^A-Za-z0-9_-]", "", str(b.get("tag", f"{proto}{port}")))
        dst.cmd(f"iperf3 -s -1 -p {port} -D --logfile /tmp/iperf_srv_{tag}.log")
        time.sleep(0.5)
        out = os.path.join(self.outdir, f"iperf_{tag}.json")
        udp = "-u" if proto == "udp" else ""
        cmd = (f"iperf3 -c {self.hosts[b['dst']]['ip']} -p {port} {udp} -b {rate}M -t {dur} "
               f"-i 1 -J --get-server-output > {out} 2>&1")
        proc = src.popen(cmd, shell=True)
        self.traffic.append({"tag": tag, "file": out, "proc": proc, "src": b["src"],
                             "dst": b["dst"], "proto": proto, "rate_mbps": rate, "port": port,
                             "t": time.time(), "duration": dur, "stopped": False})
        return {"tag": tag, "file": out}

    def traffic_stop(self, b):
        tag = str(b.get("tag", ""))
        stopped = []
        for t in self.traffic:
            if t["tag"] != tag or t["stopped"]:
                continue
            src, dst = self.net.get(t["src"]), self.net.get(t["dst"])
            src.cmd(f"pkill -f 'iperf3 -c .* -p {int(t['port'])} '")
            dst.cmd(f"pkill -f 'iperf3 -s -1 -p {int(t['port'])} '")
            try:
                t["proc"].terminate()
            except Exception:
                pass
            t["stopped"] = True
            stopped.append(tag)
        return {"stopped": stopped}

    def traffic_list(self):
        now = time.time()
        out = []
        for t in self.traffic:
            running = (not t["stopped"]) and t["proc"].poll() is None
            out.append({k: t[k] for k in ("tag", "src", "dst", "proto", "rate_mbps", "port", "t", "duration")}
                       | {"running": running, "age_s": now - t["t"]})
        return out

    def netem(self, b):
        a, n = self.net.get(b["a"]), self.net.get(b["b"])
        intf = [i for i, _ in a.connectionsTo(n)][0]
        if b.get("restore"):
            cfg = self.cfg.get(frozenset((b["a"], b["b"])), {})
            b = dict(b, delay_ms=cfg.get("delay_ms", 0), loss_pct=cfg.get("loss_pct", 0), jitter_ms=None)
        parts = []
        if b.get("delay_ms") is not None:
            parts.append(f"delay {float(b['delay_ms'])}ms")
            if b.get("jitter_ms"):
                parts.append(f"{float(b['jitter_ms'])}ms")
        if b.get("loss_pct") is not None:
            parts.append(f"loss {float(b['loss_pct'])}%")
        # TCLink: htb root 5: -> class 5:1 -> netem 10:
        out = a.cmd(f"tc qdisc change dev {intf.name} parent 5:1 handle 10: netem "
                    f"{' '.join(parts)} limit {QUEUE}")
        self.netem_state[f"{b['a']}->{b['b']}"] = {
            "delay_ms": b.get("delay_ms"), "loss_pct": b.get("loss_pct"),
            "restored": bool(b.get("restore")), "t": time.time()}
        return {"intf": intf.name, "applied": parts, "tc": out.strip() or "ok"}

    def topo_json(self):
        nodes = sorted({n for l in self.spec["links"] for n in l[:2]}) + list(self.hosts)
        links = []
        for a, b, bw, d, loss in self.spec["links"]:
            links.append({"a": a, "b": b, "port_a": self.port[(a, b)], "port_b": self.port[(b, a)],
                          "cfg": {"bw": bw, "delay_ms": d, "loss_pct": loss}})
        for h, info in self.hosts.items():
            s = info["switch"]
            links.append({"a": h, "b": s, "port_a": self.port[(h, s)], "port_b": self.port[(s, h)],
                          "cfg": {"bw": HOST_LINK["bw"]}})
        hosts = {h: dict(info, pid=self.net.get(h).pid) for h, info in self.hosts.items()}
        return {"nodes": nodes, "links": links, "hosts": hosts}

    def stop(self):
        # proc is the `sh -c` wrapper (shell=True); terminating it orphans the
        # iperf3 child, which then outlives the run, so kill iperf3 by port too
        for t in self.traffic:
            try:
                src, dst = self.net.get(t["src"]), self.net.get(t["dst"])
                src.cmd(f"pkill -f 'iperf3 -c .* -p {int(t['port'])} '")
                dst.cmd(f"pkill -f 'iperf3 -s -1 -p {int(t['port'])} '")
            except Exception:
                pass
            try:
                t["proc"].terminate()
            except Exception:
                pass
        if self.net:
            self.net.stop()


def handler(tb):
    class H(BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def _send(self, code, obj):
            body = json.dumps(obj).encode()
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _body(self):
            n = min(int(self.headers.get("Content-Length", 0)), 1 << 20)
            return json.loads(self.rfile.read(n) or b"{}")

        def do_GET(self):
            try:
                if self.path == "/stats/switches":
                    return self._send(200, sorted(int(s[1:]) for s in
                                                  {n for l in tb.spec["links"] for n in l[:2]}))
                if self.path == "/topo":
                    return self._send(200, tb.topo_json())
                m = re.fullmatch(r"/stats/port/(\d+)", self.path)
                if m:
                    return self._send(200, {m.group(1): tb.port_stats(m.group(1))})
                m = re.fullmatch(r"/stats/flow/(\d+)", self.path)
                if m:
                    return self._send(200, {m.group(1): tb.flow_stats(m.group(1))})
                if self.path == "/traffic/list":
                    return self._send(200, tb.traffic_list())
                if self.path == "/netem/state":
                    return self._send(200, tb.netem_state)
                if self.path == "/traffic/results":
                    res = {}
                    for t in tb.traffic:
                        try:
                            res[t["tag"]] = json.load(open(t["file"]))
                        except Exception:
                            res[t["tag"]] = None
                    return self._send(200, res)
                return self._send(404, {"error": "not found"})
            except Exception as e:
                return self._send(500, {"error": str(e)})

        def do_POST(self):
            try:
                b = self._body()
                if self.path == "/stats/flowentry/add":
                    tb.flow_add(b); return self._send(200, {"ok": True})
                if self.path == "/stats/flowentry/delete":
                    tb.flow_delete(b); return self._send(200, {"ok": True})
                if self.path == "/stats/flowentry/delete_strict":
                    tb.flow_delete(b, strict=True); return self._send(200, {"ok": True})
                if self.path == "/traffic/start":
                    return self._send(200, tb.traffic_start(b))
                if self.path == "/netem":
                    return self._send(200, tb.netem(b))
                if self.path == "/traffic/stop":
                    return self._send(200, tb.traffic_stop(b))
                return self._send(404, {"error": "not found"})
            except Exception as e:
                return self._send(400, {"error": str(e)})
    return H


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--topo", default="mesh", choices=list(TOPOS))
    ap.add_argument("--api", default="127.0.0.1:8080")
    ap.add_argument("--outdir", default="/tmp")
    ap.add_argument("--ready-file", default="")
    args = ap.parse_args()
    setLogLevel("warning")
    os.makedirs(args.outdir, exist_ok=True)
    tb = Testbed(TOPOS[args.topo], args.outdir)
    tb.build()
    host, port = args.api.split(":")
    srv = ThreadingHTTPServer((host, int(port)), handler(tb))   # loopback only
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    print(f"[testbed] controller REST on http://{args.api}", flush=True)
    if args.ready_file:
        open(args.ready_file, "w").write("ready\n")
    stop = threading.Event()
    import signal
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    while not stop.is_set():
        stop.wait(1)
    srv.shutdown()
    tb.stop()
    print("[testbed] stopped", flush=True)


if __name__ == "__main__":
    main()

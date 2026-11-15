#!/usr/bin/env python3
"""
winprobe.py - Windows-side probe helper for the live (real network) mode.

The C++ engine runs in WSL2, whose NAT has no IPv6 and adds a virtual hop, so
the engine asks this helper to send its probes from Windows itself. It uses
the Windows ICMP API (iphlpapi IcmpSendEcho2Ex / Icmp6SendEcho2): real ICMP /
ICMPv6 echo requests with a chosen TTL (hop limit). A router where the TTL
runs out answers "time exceeded", which reveals that router's address. No
admin rights are needed. RTT is timed here with perf_counter around the call.

Protocol: one JSON object per line on stdin, results as JSON lines on stdout.
  {"op":"batch","bid":B,"probes":[{"id":i,"dst":ip,"ttl":t,"to":ms,"at":ms}, ...]}
      each probe is sent `at` ms after the batch arrives; per probe:
      {"bid":B,"id":i,"st":"echo|ttl|unr|to|err","from":ip,"rtt":ms}
      then {"bid":B,"done":true}
  {"op":"rdns","ips":[...]}       -> {"rdns":{ip:name}}   (reverse DNS, async)
  {"op":"wlan"}                   -> {"wlan":{...}}       (netsh wlan show interfaces)
  {"op":"quit"}
"""

import ctypes
import ctypes.wintypes as wt
import json
import socket
import struct
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor

ip = ctypes.WinDLL("iphlpapi.dll", use_last_error=True)

IP_SUCCESS = 0
IP_REQ_TIMED_OUT = 11010
IP_TTL_EXPIRED_TRANSIT = 11013      # also IP_HOP_LIMIT_EXCEEDED for v6
IP_TTL_EXPIRED_REASSEM = 11014
UNREACH = {11002, 11003, 11004, 11005, 11040, 11032}   # net/host/prot/port unreachable, dest unreachable


class IP_OPTION_INFORMATION(ctypes.Structure):
    _fields_ = [("Ttl", ctypes.c_ubyte), ("Tos", ctypes.c_ubyte), ("Flags", ctypes.c_ubyte),
                ("OptionsSize", ctypes.c_ubyte), ("OptionsData", ctypes.c_void_p)]


class ICMP_ECHO_REPLY(ctypes.Structure):
    _fields_ = [("Address", ctypes.c_uint32), ("Status", ctypes.c_uint32),
                ("RoundTripTime", ctypes.c_uint32), ("DataSize", ctypes.c_uint16),
                ("Reserved", ctypes.c_uint16), ("Data", ctypes.c_void_p),
                ("Options", IP_OPTION_INFORMATION)]


class IPV6_ADDRESS_EX(ctypes.Structure):
    _pack_ = 1
    _fields_ = [("sin6_port", ctypes.c_uint16), ("sin6_flowinfo", ctypes.c_uint32),
                ("sin6_addr", ctypes.c_ubyte * 16), ("sin6_scope_id", ctypes.c_uint32)]


class ICMPV6_ECHO_REPLY(ctypes.Structure):
    _fields_ = [("Address", IPV6_ADDRESS_EX), ("Status", ctypes.c_uint32),
                ("RoundTripTime", ctypes.c_uint32)]


class SOCKADDR_IN6(ctypes.Structure):
    _fields_ = [("sin6_family", ctypes.c_uint16), ("sin6_port", ctypes.c_uint16),
                ("sin6_flowinfo", ctypes.c_uint32), ("sin6_addr", ctypes.c_ubyte * 16),
                ("sin6_scope_id", ctypes.c_uint32)]


ip.IcmpCreateFile.restype = wt.HANDLE
ip.Icmp6CreateFile.restype = wt.HANDLE
ip.IcmpSendEcho2Ex.restype = wt.DWORD
ip.IcmpSendEcho2Ex.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                               ctypes.c_uint32, ctypes.c_uint32, ctypes.c_void_p, wt.WORD,
                               ctypes.POINTER(IP_OPTION_INFORMATION), ctypes.c_void_p,
                               wt.DWORD, wt.DWORD]
ip.Icmp6SendEcho2.restype = wt.DWORD
ip.Icmp6SendEcho2.argtypes = [wt.HANDLE, wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                              ctypes.POINTER(SOCKADDR_IN6), ctypes.POINTER(SOCKADDR_IN6),
                              ctypes.c_void_p, wt.WORD, ctypes.POINTER(IP_OPTION_INFORMATION),
                              ctypes.c_void_p, wt.DWORD, wt.DWORD]
ip.Icmp6ParseReplies.restype = wt.DWORD
ip.Icmp6ParseReplies.argtypes = [ctypes.c_void_p, wt.DWORD]

PAYLOAD = b"ARE-live-probe" + b"\0" * 18          # 32 bytes, like Windows ping
_tls = threading.local()
_out_lock = threading.Lock()


def emit(obj):
    s = json.dumps(obj, separators=(",", ":"))
    with _out_lock:
        sys.stdout.write(s + "\n")
        sys.stdout.flush()


def _handles():
    if not hasattr(_tls, "h4"):
        _tls.h4 = ip.IcmpCreateFile()
        _tls.h6 = ip.Icmp6CreateFile()
        _tls.buf = ctypes.create_string_buffer(1024)
        _tls.data = ctypes.create_string_buffer(PAYLOAD, len(PAYLOAD))
    return _tls


def _status(code):
    if code == IP_SUCCESS:
        return "echo"
    if code in (IP_TTL_EXPIRED_TRANSIT, IP_TTL_EXPIRED_REASSEM):
        return "ttl"
    if code == IP_REQ_TIMED_OUT:
        return "to"
    if code in UNREACH:
        return "unr"
    return "err"


def probe(dst, ttl, timeout_ms):
    """One echo request with the given TTL. Returns (status, from_ip, rtt_ms)."""
    t = _handles()
    opt = IP_OPTION_INFORMATION(Ttl=max(1, min(255, int(ttl))))
    ctypes.memset(t.buf, 0, len(t.buf))
    if ":" in dst:
        src = SOCKADDR_IN6(sin6_family=socket.AF_INET6)
        d = SOCKADDR_IN6(sin6_family=socket.AF_INET6)
        ctypes.memmove(d.sin6_addr, socket.inet_pton(socket.AF_INET6, dst), 16)
        t0 = time.perf_counter_ns()
        ip.Icmp6SendEcho2(t.h6, None, None, None, ctypes.byref(src), ctypes.byref(d),
                          t.data, len(PAYLOAD), ctypes.byref(opt), t.buf, len(t.buf), int(timeout_ms))
        t1 = time.perf_counter_ns()
        ip.Icmp6ParseReplies(t.buf, len(t.buf))
        r = ICMPV6_ECHO_REPLY.from_buffer_copy(t.buf.raw[:ctypes.sizeof(ICMPV6_ECHO_REPLY)])
        addr = bytes(r.Address.sin6_addr)
        frm = socket.inet_ntop(socket.AF_INET6, addr) if any(addr) else ""
        code = r.Status
        if not frm and code == 0:
            code = ctypes.get_last_error() or IP_REQ_TIMED_OUT
    else:
        dst_n = struct.unpack("<I", socket.inet_aton(dst))[0]
        t0 = time.perf_counter_ns()
        n = ip.IcmpSendEcho2Ex(t.h4, None, None, None, 0, dst_n, t.data, len(PAYLOAD),
                               ctypes.byref(opt), t.buf, len(t.buf), int(timeout_ms))
        t1 = time.perf_counter_ns()
        r = ICMP_ECHO_REPLY.from_buffer_copy(t.buf.raw[:ctypes.sizeof(ICMP_ECHO_REPLY)])
        frm = socket.inet_ntoa(struct.pack("<I", r.Address)) if r.Address else ""
        code = r.Status if (n or r.Address) else (ctypes.get_last_error() or IP_REQ_TIMED_OUT)
    st = _status(code)
    if st in ("to", "err") or not frm:
        return (st if st != "echo" else "to"), "", None
    return st, frm, (t1 - t0) / 1e6


POOL = ThreadPoolExecutor(max_workers=256)


def run_batch(msg):
    bid = msg.get("bid")
    probes = msg.get("probes", [])
    t_start = time.perf_counter()
    remaining = [len(probes)]
    lock = threading.Lock()
    if not probes:
        emit({"bid": bid, "done": True})
        return

    def one(p, late_ms=0.0):
        try:
            st, frm, rtt = probe(p["dst"], p.get("ttl", 64), p.get("to", 1000))
        except Exception as e:     # bad address etc.
            st, frm, rtt = "err", "", None
            sys.stderr.write(f"[winprobe] {p.get('dst')}: {e}\n")
        out = {"bid": bid, "id": p["id"], "st": st}
        if frm:
            out["from"] = frm
        if rtt is not None:
            out["rtt"] = round(rtt, 4)
        if late_ms > 5.0:
            out["late"] = round(late_ms, 1)      # sent later than scheduled (diagnostic)
        emit(out)
        with lock:
            remaining[0] -= 1
            last = remaining[0] == 0
        if last:
            emit({"bid": bid, "done": True})

    def scheduler():
        for p in sorted(probes, key=lambda x: x.get("at", 0)):
            target = t_start + p.get("at", 0) / 1000.0
            # time.sleep() can overshoot by the OS timer tick (up to ~15 ms on Windows):
            # sleep only until 2 ms before the target, then spin for the rest
            wait = target - time.perf_counter()
            if wait > 0.002:
                time.sleep(wait - 0.002)
            while time.perf_counter() < target:
                pass
            POOL.submit(one, p, (time.perf_counter() - target) * 1000.0)

    threading.Thread(target=scheduler, daemon=True).start()


def run_rdns(msg):
    def work():
        out = {}
        for a in msg.get("ips", []):
            try:
                out[a] = socket.gethostbyaddr(a)[0]
            except Exception:
                out[a] = ""
        emit({"rdns": out})
    threading.Thread(target=work, daemon=True).start()


def parse_wlan(text):
    keys = {"Name": "name", "SSID": "ssid", "BSSID": "bssid", "Radio type": "radio",
            "Band": "band", "Channel": "channel", "Receive rate (Mbps)": "rx_mbps",
            "Transmit rate (Mbps)": "tx_mbps", "Signal": "signal", "State": "state"}
    out = {}
    for line in text.splitlines():
        if ":" not in line:
            continue
        k, v = line.split(":", 1)
        k, v = k.strip(), v.strip()
        if k in keys and keys[k] not in out:
            out[keys[k]] = v
    for k in ("rx_mbps", "tx_mbps"):
        try:
            out[k] = float(out[k])
        except Exception:
            pass
    if "signal" in out:
        try:
            out["signal_pct"] = float(out["signal"].rstrip("%"))
        except Exception:
            pass
    return out


def run_wlan():
    def work():
        try:
            txt = subprocess.run(["netsh", "wlan", "show", "interfaces"], capture_output=True,
                                 text=True, timeout=10, creationflags=0x08000000).stdout
            emit({"wlan": parse_wlan(txt)})
        except Exception as e:
            emit({"wlan": {"error": str(e)}})
    threading.Thread(target=work, daemon=True).start()


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "--trace":       # manual check: winprobe.py --trace 8.8.8.8
        dst = sys.argv[2]
        for ttl in range(1, 31):
            st, frm, rtt = probe(dst, ttl, 1000)
            print(ttl, st, frm, "-" if rtt is None else f"{rtt:.2f} ms", flush=True)
            if st == "echo":
                break
        return
    emit({"hello": "winprobe", "pid": __import__("os").getpid()})
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except ValueError:
            continue
        op = msg.get("op")
        if op == "batch":
            run_batch(msg)
        elif op == "rdns":
            run_rdns(msg)
        elif op == "wlan":
            run_wlan()
        elif op == "quit":
            break
    POOL.shutdown(wait=False, cancel_futures=True)


if __name__ == "__main__":
    main()

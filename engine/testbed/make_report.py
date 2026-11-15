#!/usr/bin/env python3
"""
Build report.md + report.html (self-contained, inline SVG charts) from a run
directory produced by run_experiment.py. Pure standard library.

    python3 make_report.py ../../results/run1
"""
import html
import json
import os
import sys


def load(run):
    j = lambda f: json.load(open(os.path.join(run, f)))
    tours = [json.loads(l) for l in open(os.path.join(run, "tournaments.jsonl")) if l.strip()]
    return j("report.json"), tours, j("timeline.json"), j("topology.json")


def svg_line(series, title, ylabel, markers=(), w=760, h=230, ymax=None):
    """series: [(name, colour, [(x,y)...])], markers: [(x, label)]"""
    pts = [p for _, _, s in series for p in s]
    if not pts:
        return "<p><em>no data</em></p>"
    x0 = min(p[0] for p in pts); x1 = max(p[0] for p in pts) or 1
    y1 = ymax if ymax is not None else max(p[1] for p in pts) * 1.1 or 1
    L, R, T, B = 55, 15, 28, 35
    sx = lambda x: L + (x - x0) / max(x1 - x0, 1e-9) * (w - L - R)
    sy = lambda y: h - B - min(y, y1) / y1 * (h - T - B)
    o = [f'<svg viewBox="0 0 {w} {h}" width="{w}" height="{h}" xmlns="http://www.w3.org/2000/svg" '
         f'style="font:12px sans-serif;background:#fff">',
         f'<text x="{L}" y="17" font-weight="bold">{html.escape(title)}</text>']
    for i in range(5):
        y = y1 * i / 4
        o.append(f'<line x1="{L}" x2="{w-R}" y1="{sy(y):.1f}" y2="{sy(y):.1f}" stroke="#eee"/>'
                 f'<text x="{L-5}" y="{sy(y)+4:.1f}" text-anchor="end">{y:.3g}</text>')
    o.append(f'<text x="12" y="{h/2}" transform="rotate(-90 12 {h/2})" text-anchor="middle">{html.escape(ylabel)}</text>')
    o.append(f'<text x="{(L+w-R)/2}" y="{h-5}" text-anchor="middle">time since engine start (s)</text>')
    for i in range(6):
        x = x0 + (x1 - x0) * i / 5
        o.append(f'<text x="{sx(x):.1f}" y="{h-B+15}" text-anchor="middle">{x:.0f}</text>')
    for x, lab in markers:
        o.append(f'<line x1="{sx(x):.1f}" x2="{sx(x):.1f}" y1="{T}" y2="{h-B}" stroke="#c00" stroke-dasharray="4 3"/>'
                 f'<text x="{sx(x)+3:.1f}" y="{T+10}" fill="#c00">{html.escape(lab)}</text>')
    ly = T + 4
    for name, col, s in series:
        if s:
            d = " ".join(f"{sx(x):.1f},{sy(y):.1f}" for x, y in s)
            o.append(f'<polyline fill="none" stroke="{col}" stroke-width="1.8" points="{d}"/>')
        o.append(f'<rect x="{w-R-150}" y="{ly}" width="10" height="10" fill="{col}"/>'
                 f'<text x="{w-R-135}" y="{ly+9}">{html.escape(name)}</text>')
        ly += 15
    o.append("</svg>")
    return "".join(o)


def fmt(v, nd=2):
    return "-" if v is None else (f"{v:.{nd}f}" if isinstance(v, float) else str(v))


def main():
    run = sys.argv[1] if len(sys.argv) > 1 else "results/run1"
    rep, tours, tl, topo = load(run)
    t0 = rep["engine_start"]
    swaps = [(s["t_engine"], f"swap->{s['to']}") for s in rep.get("swaps", [])]
    ev = {"loss": "link s1-s2 degraded", "interactive": "first dashboard fault"}.get(
        rep.get("scenario"), "congestion on")
    cong = [((rep["congestion_start"] - t0), ev)] if rep.get("congestion_start") else []
    if rep.get("scenario") == "transient" and rep.get("congestion_end"):
        cong.append((rep["congestion_end"] - t0, "congestion off"))
    marks = cong + swaps

    udp = [(r["t"] - t0, r["lost_pct"]) for r in rep.get("udp_intervals", [])]
    udp_rx = [(r["t"] - t0, r["mbps"]) for r in rep.get("udp_intervals", [])]
    tcp = [(r["t"] - t0, r["rtt_ms"]) for r in rep.get("tcp_intervals", []) if r["rtt_ms"] > 0]
    link_names = sorted({k for e in tl for k in e["links"]})
    palette = ["#1f77b4", "#ff7f0e", "#2ca02c", "#d62728", "#9467bd", "#8c564b", "#e377c2", "#7f7f7f", "#17becf"]
    delay_series, util_series = [], []
    for i, ln in enumerate(link_names):
        col = palette[i % len(palette)]
        delay_series.append((ln, col, [(e["engine_t"], e["links"][ln]["delay_ms"]) for e in tl
                                       if ln in e["links"] and e["links"][ln]["delay_ms"] is not None]))
        util_series.append((ln, col, [(e["engine_t"], 100 * e["links"][ln]["util"]) for e in tl if ln in e["links"]]))

    scen = ("scenario **interactive**: steady UDP h1->h2; faults were injected from the dashboard "
            "(see events.jsonl)" if rep.get("scenario") == "interactive" else
            f"scenario **loss**: steady {rep.get('udp_mbps')} Mb/s UDP h1->h2, link s1-s2 gets "
            f"{rep.get('loss_pct')}% loss and {rep.get('event_delay_ms')} ms one-way delay (configured: 2 ms) "
            f"in each direction at the event" if rep.get("scenario") == "loss" else
            f"scenario **congestion**: {rep.get('udp_mbps')} Mb/s UDP h1->h2 starts at the event, more than "
            f"the 10 Mb/s links on the Dijkstra path")
    md = [f"# Experiment report: `{os.path.basename(os.path.abspath(run))}`", "",
          "Real Mininet testbed, OpenFlow 1.3 switches, C++ engine. Every number below comes from packets that crossed the emulated links.", "",
          scen, "",
          "## Topology", "", "| link | capacity Mb/s | configured delay ms | configured loss % |", "|---|---|---|---|"]
    for l in topo["links"]:
        if l["a"].startswith("s") and l["b"].startswith("s"):
            md.append(f"| {l['a']}-{l['b']} | {l['cfg']['bw']} | {l['cfg']['delay_ms']} | {l['cfg']['loss_pct']} |")
    md += ["", "User hosts: " + ", ".join(f"{h} ({v['ip']}) on {v['switch']}" for h, v in topo["hosts"].items()
                                           if h.startswith("h")), ""]
    md += ["## Tournaments", ""]
    for t in tours:
        md.append(f"### #{t['id']} at {t['t']:.1f}s, trigger: {t['trigger']}")
        md.append(f"Incumbent: **{t['incumbent']['algorithm']}** `{'-'.join(t['incumbent']['path'])}`")
        md.append("")
        md.append("| algorithm | path | J(P) | runtime ms |")
        md.append("|---|---|---|---|")
        for a in t.get("algorithms", []):
            md.append(f"| {a['algorithm']} | {'-'.join(a['path'])} | {fmt(a['J'], 3)} | {fmt(a['runtime_ms'], 3)} |")
        if "arms" in t:
            md += ["", "| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |",
                   "|---|---|---|---|---|---|---|---|"]
            for a in t["arms"]:
                md.append(f"| {a['label']} | {'-'.join(a['path'])} | {fmt(a['mean_rtt_ms'])} | {a['recv']}/{a['sent']} | "
                          f"{a['ttl_switch_hops']} | {fmt(a['bottleneck_bw_mbps'])} | {fmt(a['throughput_mbps'])} | {fmt(a['goodness'], 3)} |")
            om = t["omnibus_rm_anova"]
            md += ["", f"Omnibus repeated-measures ANOVA on log10 RTT: F({om['df1']},{om['df2']}) = {fmt(om['F'], 1)}, "
                       f"p = {om['p']:.3g}, partial eta^2 = {om['eta2_partial']:.3f}", "",
                   "| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | loss constraint | C | passes |",
                   "|---|---|---|---|---|---|---|---|---|---|"]
            for x in t.get("tests", []):
                c = x["confidence"]
                md.append(f"| {x['challenger']} | {fmt(x['F'], 1)} | {x['p']:.3g} | {x['p_holm']:.3g} | {x['eta2_partial']:.3f} | "
                          f"{x['rtt_ratio']:.3f} [{x['rtt_ratio_ci'][0]:.3f}, {x['rtt_ratio_ci'][1]:.3f}] | "
                          f"{x['delta_goodness']:.2f} | {c.get('constraint') or '-'} | {c['C']:.3f} | "
                          f"{'yes' if c['passes'] else 'no'} |")
        md += ["", f"**Decision:** {t['result']}", ""]

    try:
        st = json.load(open(os.path.join(run, "status.json")))
        ing = st.get("ingestion", {})
        md += ["## Passive telemetry (tshark -> FIFO -> C++ parser)", "",
               f"Lines read {ing.get('lines')}, parsed {ing.get('parsed')}, packets with empty "
               f"`tcp.analysis.ack_rtt` handled as NaN: {ing.get('empty_ack_rtt')}.", "",
               "| peer | packets in | packets out | estimated_hops (TTL) | ACK RTT EMA ms | ACK RTT min ms |",
               "|---|---|---|---|---|---|"]
        for ip, p in sorted(ing.get("peers", {}).items()):
            md.append(f"| {ip} | {p['packets_in']} | {p['packets_out']} | {p['estimated_hops']} | "
                      f"{fmt(p['ack_rtt_ema_ms'])} | {fmt(p['ack_rtt_min_ms'])} |")
        md += ["", f"Flow-mods sent to the controller: {st['flow_mods']['sent']} "
                   f"(failed {st['flow_mods']['failed']}); telemetry sweeps: {st['telemetry_sweeps']}.", ""]
    except Exception as e:
        md += [f"(status.json unavailable: {e})", ""]

    ut = rep.get("user_traffic", {})
    md += ["## User traffic (iperf3, measured at the receiver)", ""]
    if "udp_h1_h2_after_swap" in ut:
        b, a, tc = ut["udp_h1_h2_congested_before_swap"], ut["udp_h1_h2_after_swap"], ut["tcp_h1_h2_rtt_ms"]
        md += [f"| metric | after '{ev}', before swap | after swap |", "|---|---|---|",
               f"| UDP h1->h2 loss % | {fmt(b['loss_pct']['mean'])} | {fmt(a['loss_pct']['mean'])} |",
               f"| UDP h1->h2 received Mb/s | {fmt(b['rx_mbps']['mean'])} | {fmt(a['rx_mbps']['mean'])} |",
               f"| UDP h1->h2 jitter ms | {fmt(b['jitter_ms']['mean'], 3)} | {fmt(a['jitter_ms']['mean'], 3)} |",
               f"| TCP h1->h2 RTT ms (idle: {fmt(tc['idle']['mean'])}) | {fmt(tc['congested_before_swap']['mean'])} | {fmt(tc['after_swap']['mean'])} |",
               ""]
    else:
        md += [f"```\n{json.dumps(ut, indent=2)}\n```", ""]

    with open(os.path.join(run, "report.md"), "w") as f:
        f.write("\n".join(md))

    charts = [svg_line([("UDP loss %", "#d62728", udp)], "UDP h1->h2 packet loss at receiver", "loss %", marks, ymax=100),
              svg_line([("UDP rx Mb/s", "#1f77b4", udp_rx)], "UDP h1->h2 received rate", "Mb/s", marks),
              svg_line([("TCP RTT", "#2ca02c", tcp)], "TCP h1->h2 RTT (sender kernel estimate)", "ms", marks),
              svg_line(delay_series, "Per-link one-way delay (engine telemetry)", "ms", marks),
              svg_line(util_series, "Per-link utilisation (OpenFlow port counters)", "%", marks, ymax=100)]
    body = "".join(f"<div>{c}</div>" for c in charts)
    import re as _re
    def md2html(text):
        out, in_tab = [], False
        for line in text.splitlines():
            if line.startswith("|"):
                cells = [html.escape(c.strip()) for c in line.strip("|").split("|")]
                if set("".join(cells)) <= set("-: "):
                    continue
                if not in_tab:
                    out.append("<table>"); in_tab = True
                out.append("<tr>" + "".join(f"<td>{c}</td>" for c in cells) + "</tr>")
                continue
            if in_tab:
                out.append("</table>"); in_tab = False
            line = html.escape(line)
            line = _re.sub(r"\*\*(.+?)\*\*", r"<b>\1</b>", line)
            line = _re.sub(r"`(.+?)`", r"<code>\1</code>", line)
            if line.startswith("### "): out.append(f"<h3>{line[4:]}</h3>")
            elif line.startswith("## "): out.append(f"<h2>{line[3:]}</h2>")
            elif line.startswith("# "): out.append(f"<h1>{line[2:]}</h1>")
            elif line.strip(): out.append(f"<p>{line}</p>")
        if in_tab: out.append("</table>")
        return "\n".join(out)
    page = ("<!doctype html><html><head><meta charset='utf-8'><title>ARE experiment report</title><style>"
            "body{font-family:sans-serif;max-width:1000px;margin:20px auto;color:#222}"
            "table{border-collapse:collapse;margin:8px 0;font-size:13px}td{border:1px solid #ccc;padding:3px 7px}"
            "tr:first-child td{background:#f3f3f3;font-weight:bold}svg{border:1px solid #ddd;margin:6px 0}"
            "code{background:#f3f3f3;padding:1px 4px}</style></head><body>"
            + "<h2>Charts</h2>" + body + md2html("\n".join(md)) + "</body></html>")
    with open(os.path.join(run, "report.html"), "w") as f:
        f.write(page)
    print("wrote", os.path.join(run, "report.md"), "and report.html")


if __name__ == "__main__":
    main()

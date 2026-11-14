# Experiment results (V3, real Mininet testbed)

Each folder is one complete run produced by `engine/scripts/run.sh <scenario>`.
Open `report.html` for charts and all tables; `report.md` is the same content
as text.

| folder | scenario |
|---|---|
| `congestion/` | 14 Mb/s UDP h1->h2 starts at +40 s, more than the 10 Mb/s links on the Dijkstra path |
| `loss/` | steady 6 Mb/s UDP h1->h2; at +40 s link s1-s2 gets 15% loss each way |

Files in each run:

| file | content |
|---|---|
| `engine.log` | human-readable engine log (telemetry warm-up, every tournament, every decision) |
| `tournaments.jsonl` | one JSON record per tournament: algorithm paths and J(P), arms, per-frame log10 RTT, micro-variances, RM-ANOVA, Holm, CIs, Goodness, confidence, decision |
| `status.json` | final engine state: links (delay, jitter, loss, utilisation, W_link), tshark ingestion counters, per-peer hops and ACK RTT |
| `timeline.json` | engine status sampled every 2 s during the run |
| `iperf_*.json`, `traffic.json` | raw iperf3 results of the user traffic (receiver-side for UDP) |
| `flows_final.json` | OpenFlow tables of all switches at the end, with packet counters |
| `topology.json` | the topology the testbed built (ports, configured link values, host PIDs) |
| `report.json` | before/after summary used by the report |

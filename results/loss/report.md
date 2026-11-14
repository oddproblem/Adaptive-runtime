# Experiment report: `loss`

Real Mininet testbed, OpenFlow 1.3 switches, C++ engine. Every number below comes from packets that crossed the emulated links.

scenario **loss**: steady 6.0 Mb/s UDP h1->h2, link s1-s2 gets 15.0% loss and 2.0 ms one-way delay (configured: 2 ms) in each direction at the event

## Topology

| link | capacity Mb/s | configured delay ms | configured loss % |
|---|---|---|---|
| s1-s2 | 10 | 2 | 0 |
| s2-s6 | 10 | 2 | 0 |
| s1-s3 | 100 | 5 | 0 |
| s3-s6 | 100 | 5 | 0 |
| s1-s4 | 100 | 7 | 0 |
| s4-s5 | 100 | 7 | 0 |
| s5-s6 | 100 | 7 | 0 |
| s2-s3 | 50 | 3 | 0 |
| s3-s5 | 50 | 4 | 0 |

User hosts: h1 (10.0.0.1) on s1, h2 (10.0.0.2) on s6, h3 (10.0.0.3) on s3

## Tournaments

### #1 at 42.3s, trigger: link s1-s2 loss 0.0653
Incumbent: **Dijkstra** `s1-s2-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | 12.187 | 0.011 |
| A* | s1-s3-s6 | -2.603 | 0.014 |
| ACO | s1-s3-s6 | -2.603 | 0.823 |
| GA | s1-s3-s6 | -2.603 | 2.394 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] Dijkstra | s1-s2-s6 | 9.20 | 294/400 | 3 | 4.56 | 3.35 | -1.384 |
| A*+ACO+GA | s1-s3-s6 | 20.47 | 400/400 | 3 | 98.99 | 98.99 | 4.645 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 995.5, p = 1.58e-10, partial eta^2 = 0.991

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | C | passes |
|---|---|---|---|---|---|---|---|---|
| A*+ACO+GA | 995.5 | 1.58e-10 | 1.58e-10 | 0.991 | 2.294 [2.161, 2.435] | 6.03 | 0.996 | yes |

**Decision:** HOT-SWAP Dijkstra [s1-s2-s6] -> A* [s1-s3-s6]  C=0.996

### #2 at 93.2s, trigger: periodic
Incumbent: **A*** `s1-s3-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | 0.474 | 0.028 |
| A* | s1-s3-s6 | -2.576 | 0.029 |
| ACO | s1-s3-s6 | -2.576 | 2.042 |
| GA | s1-s3-s6 | -2.576 | 3.383 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] A*+ACO+GA | s1-s3-s6 | 20.53 | 400/400 | 3 | 90.77 | 90.77 | 4.085 |
| Dijkstra | s1-s2-s6 | 8.46 | 281/400 | 3 | 9.99 | 7.01 | -1.054 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 146196.1, p = 2.91e-20, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | C | passes |
|---|---|---|---|---|---|---|---|---|
| Dijkstra | 146196.1 | 2.91e-20 | 2.91e-20 | 1.000 | 0.412 [0.410, 0.414] | -5.14 | -0.200 | no |

**Decision:** keep A* (no challenger passed)

### #3 at 183.3s, trigger: periodic
Incumbent: **A*** `s1-s3-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | 0.364 | 0.023 |
| A* | s1-s3-s6 | -2.578 | 0.034 |
| ACO | s1-s3-s6 | -2.578 | 1.190 |
| GA | s1-s3-s6 | -2.578 | 2.359 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] A*+ACO+GA | s1-s3-s6 | 20.46 | 400/400 | 3 | 90.75 | 90.75 | 4.086 |
| Dijkstra | s1-s2-s6 | 8.46 | 291/400 | 3 | 9.99 | 7.26 | -1.045 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 297110.5, p = 1.2e-21, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | C | passes |
|---|---|---|---|---|---|---|---|---|
| Dijkstra | 297110.5 | 1.2e-21 | 1.2e-21 | 1.000 | 0.414 [0.412, 0.415] | -5.13 | -0.200 | no |

**Decision:** keep A* (no challenger passed)

## Passive telemetry (tshark -> FIFO -> C++ parser)

Lines read 153117, parsed 153111, packets with empty `tcp.analysis.ack_rtt` handled as NaN: 136329.

| peer | packets in | packets out | estimated_hops (TTL) | ACK RTT EMA ms | ACK RTT min ms |
|---|---|---|---|---|---|
| 10.0.0.2 | 13787 | 128706 | 3 | 21.90 | 8.06 |
| 10.0.0.3 | 5307 | 5311 | 2 | 11.49 | 10.04 |

Flow-mods sent to the controller: 788 (failed 0); telemetry sweeps: 122.

## User traffic (iperf3, measured at the receiver)

| metric | after 'link s1-s2 degraded', before swap | after swap |
|---|---|---|
| UDP h1->h2 loss % | 15.05 | 0.00 |
| UDP h1->h2 received Mb/s | 5.10 | 6.00 |
| UDP h1->h2 jitter ms | 0.126 | 0.133 |
| TCP h1->h2 RTT ms (idle: 80.71) | 48.86 | 22.92 |

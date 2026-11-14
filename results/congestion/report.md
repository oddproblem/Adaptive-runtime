# Experiment report: `congestion`

Real Mininet testbed, OpenFlow 1.3 switches, C++ engine. Every number below comes from packets that crossed the emulated links.

scenario **congestion**: 14.0 Mb/s UDP h1->h2 starts at the event, more than the 10 Mb/s links on the Dijkstra path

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

### #1 at 42.6s, trigger: link s1-s2 loss 0.221
Incumbent: **Dijkstra** `s1-s2-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | 2.111 | 0.013 |
| A* | s1-s3-s6 | -2.602 | 0.018 |
| ACO | s1-s3-s6 | -2.602 | 1.041 |
| GA | s1-s3-s6 | -2.602 | 2.001 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] Dijkstra | s1-s2-s6 | 81.51 | 150/400 | 3 | 0.10 | 0.04 | -4.342 |
| A*+ACO+GA | s1-s3-s6 | 20.37 | 400/400 | 3 | 99.01 | 99.01 | 4.650 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 20009.9, p = 2.24e-16, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | loss constraint | C | passes |
|---|---|---|---|---|---|---|---|---|---|
| A*+ACO+GA | 20009.9 | 2.24e-16 | 2.24e-16 | 1.000 | 0.251 [0.245, 0.256] | 8.99 | repair | 1.000 | yes |

**Decision:** HOT-SWAP Dijkstra [s1-s2-s6] -> A* [s1-s3-s6]  C=1

### #2 at 93.4s, trigger: periodic
Incumbent: **A*** `s1-s3-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | -0.472 | 0.025 |
| A* | s1-s3-s6 | -2.552 | 0.035 |
| ACO | s1-s3-s6 | -2.552 | 2.745 |
| GA | s1-s3-s6 | -2.552 | 3.458 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] A*+ACO+GA | s1-s3-s6 | 20.36 | 400/400 | 3 | 82.41 | 82.41 | 3.524 |
| Dijkstra | s1-s2-s6 | 8.35 | 400/400 | 3 | 9.98 | 9.98 | -0.940 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 507181.7, p = 1.08e-22, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | loss constraint | C | passes |
|---|---|---|---|---|---|---|---|---|---|
| Dijkstra | 507181.7 | 1.08e-22 | 1.08e-22 | 1.000 | 0.410 [0.409, 0.411] | -4.46 | - | 0.500 | no |

**Decision:** keep A* (no challenger passed)

### #3 at 183.5s, trigger: periodic
Incumbent: **A*** `s1-s3-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | -0.538 | 0.013 |
| A* | s1-s2-s6 | -0.538 | 0.017 |
| ACO | s1-s3-s6 | -2.552 | 1.098 |
| GA | s1-s3-s6 | -2.552 | 2.059 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] A*+ACO+GA | s1-s3-s6 | 20.38 | 400/400 | 3 | 82.64 | 82.64 | 3.539 |
| Dijkstra+A* | s1-s2-s6 | 8.38 | 400/400 | 3 | 9.98 | 9.98 | -0.941 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 224053.9, p = 4.27e-21, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | loss constraint | C | passes |
|---|---|---|---|---|---|---|---|---|---|
| Dijkstra+A* | 224053.9 | 4.27e-21 | 4.27e-21 | 1.000 | 0.411 [0.410, 0.413] | -4.48 | - | 0.500 | no |

**Decision:** keep A* (no challenger passed)

### #4 at 273.7s, trigger: periodic
Incumbent: **A*** `s1-s3-s6`

| algorithm | path | J(P) | runtime ms |
|---|---|---|---|
| Dijkstra | s1-s2-s6 | -0.539 | 0.015 |
| A* | s1-s2-s6 | -0.539 | 0.020 |
| ACO | s1-s3-s6 | -2.553 | 1.393 |
| GA | s1-s3-s6 | -2.553 | 2.446 |

| arm | path | mean RTT ms | delivered | TTL hops | bottleneck BW Mb/s | throughput Mb/s | Goodness |
|---|---|---|---|---|---|---|---|
| [inc] A*+ACO+GA | s1-s3-s6 | 20.46 | 400/400 | 3 | 97.85 | 97.85 | 4.568 |
| Dijkstra+A* | s1-s2-s6 | 8.46 | 400/400 | 3 | 9.98 | 9.98 | -0.944 |

Omnibus repeated-measures ANOVA on log10 RTT: F(1,9) = 28173.2, p = 4.81e-17, partial eta^2 = 1.000

| challenger | F | p | p (Holm) | eta^2p | RTT ratio [95% CI] | dGoodness | loss constraint | C | passes |
|---|---|---|---|---|---|---|---|---|---|
| Dijkstra+A* | 28173.2 | 4.81e-17 | 4.81e-17 | 1.000 | 0.414 [0.409, 0.419] | -5.51 | - | 0.500 | no |

**Decision:** keep A* (no challenger passed)

## Passive telemetry (tshark -> FIFO -> C++ parser)

Lines read 343948, parsed 343942, packets with empty `tcp.analysis.ack_rtt` handled as NaN: 322046.

| peer | packets in | packets out | estimated_hops (TTL) | ACK RTT EMA ms | ACK RTT min ms |
|---|---|---|---|---|---|
| 10.0.0.2 | 16701 | 310814 | 3 | 21.37 | 8.19 |
| 10.0.0.3 | 8193 | 8234 | 2 | 11.05 | 10.04 |

Flow-mods sent to the controller: 1028 (failed 0); telemetry sweeps: 152.

## User traffic (iperf3, measured at the receiver)

| metric | after 'congestion on', before swap | after swap |
|---|---|---|
| UDP h1->h2 loss % | 30.13 | 0.00 |
| UDP h1->h2 received Mb/s | 9.81 | 14.00 |
| UDP h1->h2 jitter ms | 0.403 | 0.079 |
| TCP h1->h2 RTT ms (idle: 66.81) | 84.48 | 22.66 |

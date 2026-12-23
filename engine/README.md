# Statistically-gated adaptive routing for SDN

A C++17 routing engine that watches a real emulated network, measures every
link, computes paths with four algorithms, tests the candidate paths against
each other with real ICMP probes and a Dual-ANOVA, and hot-swaps user traffic
to a better path through OpenFlow 1.3 flow-mods only when the evidence supports
it. (Motivation: the fast-changing links expected in 6G-era networks, where a
load-unaware shortest path goes stale quickly.)

Nothing is simulated inside the engine. Packets cross Linux veth links shaped
by `tc` (htb bandwidth, netem delay/loss, bounded queues), forwarded by Open
vSwitch switches that only move packets according to the flows the engine
installs. Congestion, queueing delay and loss in the results are produced by
real traffic.

## Layers (architecture 2.jpeg)

| Layer | Implementation |
|---|---|
| Telemetry: packet capture | `tshark -i h1-eth0 -s 96 -T fields -e frame.time_epoch -e ip.src -e ip.dst -e ip.ttl -e tcp.analysis.ack_rtt -e frame.len -l > /tmp/tshark_stream`, run inside host h1's network namespace; async C++ reader on the FIFO (`src/ingestion.cpp`) |
| Telemetry: connection monitoring | per-peer view built from the capture: packets, rate in/out, TCP ACK RTT, `estimated_hops` from TTL |
| Telemetry: active ICMP probing | raw ICMP sockets opened inside Mininet host namespaces via `setns` (`src/icmp_prober.cpp`); per-link probes between monitor hosts (`src/telemetry.cpp`) |
| Telemetry: link load | OpenFlow port counters (`GET /stats/port/<dpid>`) -> utilisation |
| ML inference | XGBoost **regressor** via the C API: z-normalised [delay, loss, 1/bottleneck BW] -> per-link weight `W_link` (`src/ml_engine.cpp`). No classifier: the dataset's scenario labels are not used |
| Path computation | Dijkstra, A*, ACO, GA on the measured graph (`src/algorithms.cpp`) |
| Path evaluation | J(P) cost and Goodness G (`src/goodness.cpp`) |
| Statistical arbitration | Dual-ANOVA: log10 RTT, micro-variance (within block, across blocks), repeated-measures ANOVA over interleaved rounds, Holm-Bonferroni, F / partial eta^2 / 95% CI, all with exact F and t distributions (`src/anova.cpp`) |
| Decision | confidence from eta^2, CI and dGoodness, Holm p as a gate, 30 s dwell timer (`src/decision.cpp`) |
| SDN integration | OpenFlow 1.3 flow-mods as Ryu `ofctl_rest` JSON (`src/sdn.cpp`), make-before-break hot swap |
| SDN controller | `testbed/testbed.py`: Ryu-compatible REST (`/stats/flowentry/add`, `/stats/port`, `/stats/flow`) pushing rules to the switches over OpenFlow 1.3 |
| Switches | Mininet + Open vSwitch, OpenFlow 1.3, fail-mode secure |

## The math

All inputs are z-score normalised with statistics from `network_dataset_raw.csv`
(`models/v3/normalization.json`) before weighting.

Path aggregates (the non-additive part):

* Delay(P) = sum of link one-way delays
* Loss(P) = 1 - prod(1 - loss_e)
* BottleneckBW(P) = min over links of available bandwidth = capacity * (1 - utilisation)
* Efficiency(P) = prod(1 - loss_e)
* **Throughput(P) = BottleneckBW(P) * Efficiency(P)**
* Hops(P) = switch-to-switch links

Cost (minimised by ACO and GA):
`J(P) = Wd*z(Delay) + Wl*z(Loss) + Wb*z(1/BottleneckBW) + Wh*z(Hops)`

Goodness (separate from link cost; computed from the *measured* probe results):
`G = W_hops*z(Hops) + W_bw*z(Bandwidth) + W_latency*z(Latency) + W_tp*z(Throughput)`,
with Latency = measured mean RTT, Efficiency = measured delivery ratio,
Throughput = Bandwidth * Efficiency.

Algorithms:

* **Dijkstra** - the default protocol: additive cost = link delays measured at start-up (static, like OSPF costs). Exactly optimal for that single additive cost, does not react to load.
* **A\*** - additive cost = live ML `W_link`, admissible heuristic hop-distance * min(W_link).
* **ACO** - ants guided by pheromone and 1/W_link, scored by J(P).
* **GA** - loop-free paths evolved by crossover/mutation under fitness J(P).

Probing (spec section 4): for every arm (the installed path plus each distinct
challenger path) 10 frames x 5 blocks x 8 ICMP echoes = 400 probes, interleaved
round by round with rotated arm order. A block counts only with >= 3 replies.
Probe steering rules match ICMP only (shadow routing), so user traffic is never
moved by an experiment.

Decision (spec section 6), per challenger:
`C = 0.40*eta2_partial + 0.35*s_ci + 0.25*s_g`, where s_ci is +1..-1 from the
95% CI of the paired log10-RTT difference (positive only if the whole CI says
the challenger is faster), s_g = clamp(dG, -1, 1). Swap iff C > 0.70, the
Holm-adjusted p < 0.05 and the 30 s dwell time has expired.

Multi-constraint feasibility comes first: an arm whose measured probe loss is
significantly above the loss budget (Wilson 95% lower bound > 3%) or whose
mean RTT exceeds 150 ms is infeasible. An infeasible challenger can never win
(s_ci = -1). If the incumbent is infeasible and the challenger is
significantly within budget (Wilson upper bound <= 3%), a slower RTT cannot
veto the repair (s_ci = +1). Without this rule a fast but lossy path is never
left, because loss does not show up in the RTT of the probes that survive.

## Run it

Needs WSL2 (Windows) or Linux with root, Ubuntu packages:

```
apt install mininet openvswitch-switch tshark iperf3 iproute2 iputils-ping \
    python3-xgboost python3-pandas python3-sklearn python3-numpy python3-scipy \
    libcurl4-openssl-dev g++ cmake make
```

From Windows:

```
powershell -ExecutionPolicy Bypass -File engine\run_in_wsl.ps1               # congestion scenario
powershell -ExecutionPolicy Bypass -File engine\run_in_wsl.ps1 loss          # link-loss scenario
powershell -ExecutionPolicy Bypass -File engine\run_in_wsl.ps1 interactive   # you inject faults
powershell -ExecutionPolicy Bypass -File engine\run_in_wsl.ps1 dashboard     # replay finished runs
```

Inside Linux/WSL as root: `bash engine/scripts/run.sh [congestion|loss|transient|interactive]`.
`transient` is congestion that appears at +40 s and disappears at +120 s: it tests
the swap away from the congested path and the recovery back to the faster one.

Goodness bandwidth is `min(bottleneck bandwidth, headroom x measured demand)`
(`goodness_demand_headroom` = 2 in `config/engine_v3.json`, 0 = raw bottleneck
bandwidth). Capacity far beyond what the traffic can use is not a benefit, so a
10 Mb/s path that carries a 2 Mb/s load is no longer penalised against a 100 Mb/s
path. The Goodness formula itself is unchanged.

### Live dashboard

Every run starts a dashboard at **http://localhost:8090** (the browser opens
by itself). It shows:

* the network map: switches, user hosts and (optionally) monitor hosts, laid
  out as a track diagram with one lane per separate route. The path carrying
  h1<->h2 user traffic is solid blue, a path being probed has orange dashes
  around it. The red share of a line is the measured loss, its filled core is
  the utilisation, and it has one cross tick per millisecond of measured
  delay. Line width is the configured capacity. In a live run, moving marks
  follow the OpenFlow flow counters; a recording has none, so nothing moves;
* a timeline of the path in use, tournaments, loss and round-trip time;
* the running tournament: round by round, per-arm RTT and probes returned;
  afterwards every algorithm's path and J(P), measured arms, RM-ANOVA, Holm,
  CIs, Goodness, the confidence breakdown against the threshold and a
  plain-language reason for the decision;
* the decision history (every switch or keep, and why), link table, link
  delay over time, tshark ingestion (packets, hops from TTL, ACK RTT) and
  the user traffic generators.

`run_in_wsl.ps1 interactive` runs for 30 minutes without a scripted fault:
use the dashboard buttons to start/stop congestion, degrade/repair any link
with real `tc` loss and extra delay (added on top of the link's configured
delay; "repair" restores the configured values), request a tournament, or
stop the run.
`run_in_wsl.ps1 dashboard` only serves the dashboard, to replay finished
runs with a time slider. `http://localhost:8090/?run=<name>` opens a run directly.

Each run writes `results/<scenario>/`: `engine.log`, `tournaments.jsonl`
(every algorithm path, arm, ANOVA, CI, confidence), `status.json`,
`timeline.json`, iperf3 results, final switch flow tables, `report.md` and a
self-contained `report.html` with charts.

## Live mode: your PC's real traffic

`powershell -ExecutionPolicy Bypass -File engine\run_live.ps1 [-Minutes 30] [-AccessMbps 100]`
(asks for administrator rights through UAC, because Npcap is installed as
admin-only). Then use the PC normally: YouTube, streaming, downloads,
torrents. The dashboard opens at `http://localhost:8090/live`. Stop with
Ctrl+C in that window or the "stop live run" button. Mininet is not started.

**The engine never changes how the PC routes.** What it does:

1. **Ingestion.** tshark on Windows captures the Wi-Fi adapter and pipes its
   field output into a FIFO in WSL (`/tmp/are_live_tshark`). The first six
   fields are the spec's; the live mode adds IPv6, ports, protocol stack,
   TLS/QUIC SNI, DNS answers, retransmissions and the TCP handshake RTT, so each
   remote host gets a name (`*.googlevideo.com`) and an app label (YouTube
   video, BitTorrent / P2P, HTTPS, QUIC, ...). Only header fields are used.
2. **Discovery.** Every 5 s the engine takes the 8 hosts you exchanged the
   most bytes with in the last 60 s (plus two reference targets, Google DNS
   v4/v6) and sends real ICMP echoes with TTL 1, 2, 3, ... towards each
   (`live/winprobe.py`, Windows ICMP API, from the PC's own address; WSL2's
   NAT has no IPv6). Routers where the TTL runs out answer "time exceeded":
   home router, ISP, transit, CDN. Routes towards all destinations are merged
   into one directed graph of IP addresses.
3. **Link measurement** (`netmap.h`). For a link u -> v on the route to d, the
   link's contribution is `RTT_d(v) - RTT_d(u)`, both from probes towards d,
   so they share the path up to u. Routers answer TTL probes from a slow
   control plane, so a router's RTT is taken as the minimum of its own and every
   later hop's RTT in that sweep (it cannot be farther than a router behind it).
   One-way delay = contribution / 2 (EMA). Loss only counts if it persists to
   every later hop (routers rate-limit "time exceeded"). For hosts that ignore
   ping, the last link uses tshark's TCP handshake RTT. Wi-Fi link capacity is
   the adapter's PHY rate (netsh); links beyond the home router get the access
   capacity (`-AccessMbps`, raised to the peak throughput observed);
   utilisation is your measured traffic on each link.
4. **The same engine.** XGBoost W_link per link; Dijkstra on the start-up
   delays (frozen after 3 sweeps); A* on W_link; ACO and GA on J(P); Goodness;
   per destination.
5. **Improvement over Dijkstra.**
   *Predicted* (every sweep): the engine's best path (lowest J among the four)
   versus Dijkstra's, as RTT %, dGoodness and dJ, then averaged with weights =
   bytes per destination in the last 60 s.
   *Verified* (tournaments): when a destination has more than one candidate
   path, the engine runs the Mininet tournament: 10 interleaved rounds x 5
   blocks x 8 probe sets per arm, RM-ANOVA on log10 RTT, Holm, 95% CI,
   C = 0.4 eta2 + 0.35 s_ci + 0.25 s_g, dwell. A path that no real route follows
   (hypothetical) cannot be pinged directly, so its RTT is **composed** from
   real probes: the path is cut into segments that lie on real routes, each
   segment is measured as `RTT_r(end) - RTT_r(start)` with TTL-limited probes
   towards that route's destination, and the segments are summed per probe set.
   The real route itself is one segment (an echo to the destination).
   A passing challenger is a *virtual* switch: the engine records what it would
   do and the verified RTT difference to Dijkstra (with CI).

What to expect: on a home connection most destinations share one route up to
the ISP core and alternatives appear only where routes towards different hosts
cross (CDNs, transit, IXPs) or where load balancers split traffic. Where all
four algorithms agree the engine reports 0%, and when a tournament finds no
significant difference the engine keeps Dijkstra's path. Both are measured
results.

Live-mode limits: per-link bandwidth on the internet is not measurable, so
capacities are the Wi-Fi PHY rate and the access estimate; "time exceeded"
RTTs are noisier than data-plane RTTs; a hypothetical path's RTT is a sum of
measured segments, not a measurement of a packet that took that path (the PC
cannot source-route); ICMP rate-limiting lowers the share of complete probe
sets on some paths, which is why Goodness efficiency uses the persistent-loss
estimate, not the raw reply ratio.

## Measured results

Both scenarios run on the `mesh` topology: h1 on s1, h2 on s6. The baseline
Dijkstra path s1-s2-s6 has the lowest delay (2+2 ms) but only 10 Mb/s; the
alternative s1-s3-s6 is 5+5 ms with 100 Mb/s. Full tables, charts and raw
data are in `results/<scenario>/report.html`.

**Idle network** (first tournament of the earlier runs and every tournament
after a swap): Dijkstra's path is faster (8.4 ms vs 20.4 ms RTT, RTT ratio
0.41, p < 1e-20). The engine still keeps the incumbent after a swap because
the Goodness difference (bandwidth 10 vs ~83 Mb/s) is -4.5, giving C = 0.50 <
0.70, so it does not flap back.

**Loss** (`results/loss`): 6 Mb/s UDP h1->h2, at +40 s link s1-s2 gets 15%
loss each way. Probes on the Dijkstra path: 294/400 delivered, 9.2 ms; on
s1-s3-s6: 400/400, 20.5 ms. The latency CI alone says "challenger 2.29x
slower", but the incumbent violates the loss budget, so the swap fires
(C = 0.996). User traffic, measured at the iperf3 receiver:

| | after the fault, before swap | after swap |
|---|---|---|
| UDP loss | 15.05 % | 0.00 % |
| UDP received | 5.10 Mb/s | 6.00 Mb/s |
| TCP RTT | 48.9 ms | 22.9 ms |

**Congestion** (`results/congestion`): at +41 s a 14 Mb/s UDP stream starts
over the 10 Mb/s Dijkstra path. Real queueing: probes on s1-s2-s6 average
~81 ms with heavy loss, s1-s3-s6 stays at 20.4 ms with 400/400 delivered (RTT
ratio 0.25, CI [0.245, 0.256]). The engine hot-swaps at +75 s (C = 1.00) and
keeps the new path in the three later tournaments (C = 0.50). The OpenFlow
counters of the swapped rules show ~264,000 packets (439 MB) forwarded via
s1-s3-s6.

| | congested, before swap | after swap |
|---|---|---|
| UDP loss | 30.13 % | 0.00 % |
| UDP received | 9.81 Mb/s | 14.00 Mb/s |
| UDP jitter | 0.403 ms | 0.079 ms |
| TCP RTT | 84.5 ms | 22.7 ms |

tshark ingestion in that run: 343,948 lines read, 343,942 parsed, 322,046 with
an empty `tcp.analysis.ack_rtt` handled as NaN; `estimated_hops` 3 to h2 and 2
to h3, matching the switch count of each path because the switches decrement
TTL.

## Machine learning: what it does and does not do

* **XGBoost link scorer (`W_link`).** Trained by `ml/train_regressor.py` on
  `network_dataset_raw.csv`, a synthetic dataset. Inputs: delay, loss and
  1/bottleneck bandwidth; target: the dataset's `100 - score`. The held-out
  R^2 of 0.997 (`models/v3/regressor_metrics.json`) is high because that score
  is almost a fixed function of loss and latency (inverse bandwidth carries
  ~0.4% of the importance), so the model mostly reproduces a formula. Treat
  `W_link` as a learned delay/loss penalty used by A*, not as evidence that ML
  improves routing. Known gap (`issues.md` 3.1): the prediction is clamped at
  0, so links under ~10 ms all score 0 and A* cannot tell them apart.
* **Swap decisions are statistical, not learned.** The repeated-measures
  ANOVA, Holm-Bonferroni correction, confidence intervals and the Wilson loss
  budget in `decision.cpp` decide every swap.
* **Link forecaster (experimental, not wired in).** `ml/forecast_link.py`
  asks whether the engine could see trouble coming: from each link's recent
  telemetry in `results/*/timeline.json` it predicts delay, loss and
  utilisation 10 s ahead and compares a ridge model with last-value, EWMA and
  trend baselines, using leave-one-run-out and chronological splits (no
  shuffling). On the two committed runs (1,143 link-time samples):

  | test run (leave-one-run-out) | model | delay MAE, all / transitions (ms) | loss MAE, all / transitions |
  |---|---|---|---|
  | congestion | last value | 0.21 / 8.57 | 0.0013 / 0.183 |
  | congestion | EWMA | 0.18 / 6.84 | 0.0012 / 0.154 |
  | congestion | ridge | 0.37 / 7.16 | 0.0024 / 0.157 |
  | loss | last value | 0.23 / 8.78 | 0.0036 / 0.057 |
  | loss | EWMA | 0.25 / 6.05 | 0.0036 / 0.053 |
  | loss | ridge | 0.46 / 5.48 | 0.0131 / 0.161 |

  "Transitions" are the 5-25 points per run where the value 10 s later
  differs from the current one by more than a threshold. Result: no model
  beats persistence overall; EWMA and ridge are better only on delay
  transitions. On the 3% loss trigger (an alarm counts as true only if the
  observed loss crosses within the next 10 s), ridge missed the loss event and
  5 of its 12 alarms were false; persistence and trend raised no false alarms.
  The reason is the scenarios themselves: both faults are step changes
  (traffic or loss switched on at +40 s), so nothing in the telemetry precedes
  them. Two runs with one event each is a smoke test of the method, not
  evidence. The forecaster stays out of the swap logic until ramped faults
  (for example the `transient` scenario, or a slowly growing UDP load) show a
  positive lead time on held-out runs. Every new `results/<run>/timeline.json`
  is picked up automatically: `python engine/ml/forecast_link.py --results results`.
  On six runs kept locally (the two above plus `interactive`,
  `interactive_selftest`, `loss_check` and `transient`, not committed), ridge
  raised a true alarm 2.8-8.9 s before the observed crossing on 4 of the 8 links
  that crossed the trigger, at the cost of 41 false alarms out of 301
  (persistence: 0 of 271). That trade-off is why it is not in the swap logic.
  Metrics for the committed runs: `ml/forecast_metrics.json`.

## Testing

* `tests/unit_tests.cpp`: 27 deterministic checks of the F and t
  distributions, ANOVA, Holm, the tshark parser, all four path algorithms,
  path metrics, Goodness, IPv6 canonicalisation and the decision layer
  (including equal latency with different loss, and lower-bandwidth
  challengers). `tests/check_stats.py` cross-checks the statistics against scipy.
* `tests/concurrency_test.cpp`: two telemetry writers, the ML
  snapshot/apply step and three decision readers hammer the shared topology
  at once, using the same locking the engine uses. It passes cleanly under
  ThreadSanitizer; `./concurrency_test --unsafe` drops the lock in one reader
  and TSan reports the data race, which shows the test can catch one.
* The network-free targets build without libcurl or XGBoost:

  ```
  cmake -S engine -B build -DARE_TESTS_ONLY=ON -DARE_SANITIZE=thread   # or address,undefined, or empty
  cmake --build build -j && ctest --test-dir build --output-on-failure
  ```

  On kernels with high mmap randomisation, TSan needs
  `sudo sysctl vm.mmap_rnd_bits=28` (or `setarch -R`).
* CI (`.github/workflows/ci.yml`) runs the tests plain, under TSan and under
  ASan + UBSan, does a full engine build against libcurl and the XGBoost C
  API, and runs the forecaster on the committed telemetry.
* Mininet scenarios need root and Open vSwitch, so they are not run in CI.

## Layout

```
engine/
  src/, include/       C++ engine (see table above)
  tests/               unit tests, concurrency test, scipy cross-check of the statistics
  ml/train_regressor.py  W_link regressor (regression only)
  ml/forecast_link.py  10 s link forecaster vs persistence/EWMA (experimental)
  ml/forecast_metrics.json  its output on the committed runs
  models/v3/           regressor.json, scaler, normalization stats, metrics
  testbed/testbed.py   Mininet topology + Ryu-compatible OpenFlow controller
  testbed/run_experiment.py, make_report.py
  config/engine_v3.json
  live/winprobe.py     Windows ICMP probe helper (live mode)
  src/live_*.cpp, netmap.cpp, winprobe.cpp   live mode (live_engine binary)
  config/live.json, run_live.ps1, scripts/run_live.sh
  dashboard/index.html, live.html   testbed page (/) and live-mode page (/live)
  dashboard/assets/    shared stylesheet, script and font (Overpass, SIL OFL 1.1)
  third_party/nlohmann/json.hpp (MIT)
```

## Limits (read before quoting results)

* The controller is a thin Ryu-compatible REST service that programs the
  switches with `ovs-ofctl` over OpenFlow 1.3, not Ryu itself: the Ubuntu
  `python3-os-ken` package ships without the controller apps and Ryu does not
  run on this Python 3.14. The engine speaks the Ryu `ofctl_rest` JSON format,
  so pointing `api` at a real Ryu with `ofctl_rest` needs no engine change,
  except `/topo`, which Ryu's `rest_topology` provides in a different format.
* Link capacity is the provisioned rate from the topology inventory (like an
  interface speed); utilisation and therefore available bandwidth are measured.
* The regressor is trained on synthetic data; see "Machine learning" above.
* Results come from one run per scenario (`results/<scenario>/report.json` as
  committed). A later local rerun of the congestion scenario measured 30.74%
  UDP loss before the swap instead of 30.13%; the tables here quote the
  committed run only.
* Dijkstra uses static start-up costs by design (it models the default,
  load-unaware protocol). A load-aware Dijkstra on live delay would also move
  away from a congested link; the comparison here is static shortest-path vs
  measured, multi-constraint adaptive routing.
* One-way link delay is RTT/2 between monitor hosts; one-way loss assumes the
  same loss in both directions.
* Single probe pair (h1 -> h2) decides; a swap re-routes all user host pairs
  with the winning algorithm.

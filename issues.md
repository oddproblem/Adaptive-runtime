# 6G Routing Engine (V3) — Codebase & Systems Audit Report

This report consolidates peer review feedback across **Decision Logic, Concurrency, Machine Learning, Security, SDN Flow Hygiene, Telemetry, and Build Automation**.

## Status (December 2026)

| Severity | Issue | Status |
| :--- | :--- | :--- |
| CRITICAL | No switch back to the faster path after congestion clears | Fixed in 6b6c008: demand-aware Goodness (bandwidth capped at 2x measured demand) plus a demand-drop trigger |
| MAJOR | Asymmetric Goodness clamp distorting the threshold | Fixed in 6b6c008 together with demand-aware Goodness |
| MAJOR | No traffic-demand awareness | Fixed in 6b6c008 |
| MAJOR | Lossy path kept when latency is equal | Fixed in 6b6c008: a loss repair is significant on its own Wilson-bound evidence; unit-tested |
| MINOR | No unit tests for equal-latency cases | Fixed: 4 equal-latency decision checks in `tests/unit_tests.cpp` |
| CRITICAL | Unsynchronised topology reads (data race) | Fixed: engine reads locked in 6b6c008; the telemetry ML step now snapshots features and writes weights under the lock (`Topology::linkFeatureSnapshot` / `applyLinkWeights`). `tests/concurrency_test.cpp` passes under ThreadSanitizer, and its `--unsafe` control is flagged |
| MAJOR | One-direction probe pair matching | Fixed in 6b6c008 |
| CRITICAL | `W_link` clamped to 0 for sub-10 ms links | Open. Documented in the README; needs retraining on per-link testbed ranges |
| MAJOR | Regressor trained on synthetic dataset ranges | Open. Documented in the README |
| CRITICAL | World-writable FIFO | Fixed in 6b6c008: `mkfifo(..., 0600)` in ingestion and live capture |
| MAJOR | Heap work after `fork()` | Fixed in 6b6c008: exec arguments prepared before fork |
| MAJOR | Unauthenticated dashboard POST endpoints | Fixed in 6b6c008: token, JSON content type, Host/Origin checks, PID validation |
| MAJOR | `delete_strict` without priority | Fixed in 6b6c008 |
| MAJOR | No rollback on flow-install failure | Fixed in 6b6c008: checked flow-mods with an RAII cookie guard |
| MAJOR | IPv6 compared as strings | Fixed in 6b6c008: binary compare; unit-tested |
| MAJOR | Stale `dest_ttl` | Fixed in 6b6c008 |
| MAJOR | `run.sh` reports build ok on failure | Fixed in 6b6c008 |
| MAJOR | Result JSON read before it is complete | Fixed in 6b6c008: complete iperf3 results and atomic JSON writes |

Sanitizer CI (plain, TSan, ASan + UBSan) runs on every push: `.github/workflows/ci.yml`.

The original audit tables follow unchanged.

---

## 1. Decision Engine & Routing Hysteresis (`decision.cpp`)

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **CRITICAL** | `decision.cpp` | **Fails to switch back to faster path after congestion clears** | In Tournaments 2–4, the original path ($s_1-s_2-s_6$) was **59% faster with 0% loss**, but the engine remained stuck on $A^*$ ($s_1-s_3-s_6$). The system successfully diverts away from congestion, but fails to recover back to optimal paths. |
| **MAJOR** | `decision.cpp` | **Asymmetric Goodness score ($s_g$) clamp distorting threshold** | In the confidence formula $C = 0.40\eta^2 + 0.35s_{ci} + 0.25s_g$, $s_g$ is clamped to $[-1, 1]$. Because of this clamping, lower-bandwidth but faster paths unintentionally have their effective threshold reduced to $\approx 0.5$ (or blocked from reaching $0.70$), preventing legitimate recovery swaps. |
| **MAJOR** | `decision.cpp` | **Lack of actual traffic demand awareness** | Path evaluation compares raw link capacity rather than the **actual application demand**. A low-capacity link (e.g., 10 Mb/s) that easily satisfies current traffic (e.g., 2 Mb/s) is penalized as if it were congested, blocking the use of shorter, lower-latency paths. |
| **MAJOR** | `decision.cpp` | **Lossy paths not abandoned when latency is equal** | When two paths exhibit similar latency, the engine fails to switch away from a lossy path because latency parity masks the packet drop differential in the statistical scoring. |
| **MINOR** | `tests/` | **Missing unit tests for equal-latency scenarios** | There are no unit tests covering cases where challenger and incumbent paths have identical latency but differing loss rates or bottleneck bandwidths. |

---

## 2. Concurrency & Thread Safety (`engine.cpp`, `telemetry.cpp`)

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **CRITICAL** | `engine.cpp`, `telemetry.cpp` | **Unsynchronized topology reads (Data Race)** | Both `engine.cpp` and `telemetry.cpp` read the global topology object `topo_` without acquiring `topo_.mtx()`. This causes data races and memory corruption when telemetry updates links concurrently with path-finding. |
| **MAJOR** | `engine.cpp` | **Unidirectional probe pair matching** | In `engine.cpp`, probe pair lookup only checks one direction (`src -> dst`) rather than matching bidirectional flows (`src <-> dst`), causing probe replies or reverse flows to be dropped or misattributed. |

---

## 3. Machine Learning & Model Calibration (`ml/`, `train_regressor.py`)

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **CRITICAL** | `ml_engine.cpp` | **Regressor link weight drops to 0 for sub-10ms delays** | For link latencies below 10 ms, the predicted link weight $W_{link}$ saturates at 0, removing all differentiation between high-speed paths. |
| **MAJOR** | `train_regressor.py` | **Model trained on mismatched dataset ranges** | The regressor was trained on global synthetic distributions rather than per-link testbed ranges. It needs to be retrained on actual per-link testbed measurements. |
| **MINOR** | `train_regressor.py` | **Hardcoded training values** | Script contains hardcoded parameters and scale factors that do not generalize across varying network topologies. |

---

## 4. Security & Ingestion Pipeline (`ingestion.cpp`, `capture.cpp`, `server.py`)

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **CRITICAL** | `capture.cpp` | **Insecure FIFO file permissions (`0666`)** | The named pipe in `/tmp` is created with world-writable permissions (`0666`). Any unprivileged local user or process can inject forged packet streams into the C++ engine. Must use `mkdtemp` with `0700` / `0600` permissions. |
| **MAJOR** | `ingestion.cpp` | **Unsafe fork/exec pattern** | Command string construction occurs after `fork()`. Command strings should be prepared *before* `fork()`, and the child process should strictly use `execlp()` + `dup2()` without post-fork heap allocations. |
| **MAJOR** | `dashboard/server.py` | **Unauthenticated & unvalidated HTTP POST endpoints** | `/api/control/<name>` accepts arbitrary plain text and unvalidated POST bodies from any caller. Requires: <br>1. Strict JSON-only validation.<br>2. CSRF/Session token verification.<br>3. PID validation before issuing process control commands. |

---

## 5. SDN Controller & OpenFlow Rule Hygiene (`testbed.py`, `probing.cpp`)

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **MAJOR** | `testbed.py` | **Imprecise flow deletion (`delete_strict`)** | The `delete_strict` OpenFlow flow-mod implementation lacks explicit `priority` matching alongside `strict: true`, leading to accidental deletion of unintended overlapping switch rules. |
| **MAJOR** | `probing.cpp` | **Missing rollback on flow installation failure** | `addFlow` and `deleteFlow` return values are ignored without error checking. Needs an **RAII Scope Guard** to automatically roll back installed shadow probe rules if any step during tournament setup fails. |

---

## 6. Telemetry, Graph Mapping & Platform Scripts

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **MAJOR** | `live_capture.cpp` | **String-based IPv6 address comparison** | IPv6 addresses are compared as raw text rather than binary `struct in6_addr`, causing mismatches between canonical and compressed representations (e.g., `::1` vs `0:0:0:0:0:0:0:1`). |
| **MAJOR** | `netmap.cpp` | **Stale `dest_ttl` during route expansion** | When the network graph grows dynamically, `netmap.cpp` reuses cached, stale `dest_ttl` values, leading to incorrect hop-distance calculations. |
| **MINOR** | `winprobe.py` | **Delayed probe packets** | Occasional scheduling jitter causes late probe transmissions. |
| **MINOR** | `timeline.json` | **Missing fields for dashboard replay** | Key telemetry entries are omitted in certain event records, causing visual gaps during dashboard time-slider replays. |

---

## 7. Build Automation & Experiment Runners

| Severity | Component | Issue Summary | Technical Description & Impact |
| :--- | :--- | :--- | :--- |
| **MAJOR** | `run.sh` | **False-positive build success** | `run.sh` continues and logs "build ok" even when the CMake/compilation step fails, masking fatal C++ build errors. |
| **MAJOR** | `run_experiment.py` | **Premature JSON read race condition** | `run_experiment.py` reads result JSON files before the C++ engine has completely flushed and closed them on disk. |
| **MINOR** | `run_live.ps1` | **Intermittent script termination** | Script terminates abruptly under certain Windows PowerShell environment setups. |
| **FEATURE** | `testbed/` | **Missing dynamic congestion scenario** | The existing testbed only tests permanent congestion. It lacks an intermittent scenario where congestion appears, peaks, and disappears, which is needed to test bidirectional switching and recovery. |


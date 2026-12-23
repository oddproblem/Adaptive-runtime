# Adaptive Routing Engine

A routing engine that watches a real network, measures every link, uses machine learning to score the links, proves with statistics that a better path exists, and only then moves the traffic.

It runs in two modes:

* **Testbed mode.** A virtual network (Mininet and Open vSwitch) is built on your computer. The engine controls its switches through OpenFlow and really moves traffic from one path to another.
* **Live mode.** The engine watches the real traffic of your own computer (YouTube, downloads, torrents, anything), maps the routers between you and the internet, and reports how much better it believes it could do than the standard shortest-path routing. It never changes how your computer routes anything.

Everything the engine reports is measured from real packets. Nothing inside the engine is simulated or invented.

<p align="center"><img src="docs/images/pipeline-animation.gif" alt="Animated walkthrough of the pipeline" width="900"></p>

*How the engine measures links, runs a tournament of candidate paths, passes the decision gates and swaps traffic. Result numbers are from results/congestion. Interactive version with a timeline: [`docs/pipeline-animation.html`](docs/pipeline-animation.html) (download and open it).*

---

## Contents

1. [What is this, in plain words](#1-what-is-this-in-plain-words)
2. [Why it exists](#2-why-it-exists)
3. [What it is for](#3-what-it-is-for)
4. [What it achieved](#4-what-it-achieved)
5. [Quick start for Windows](#5-quick-start-for-windows)
6. [Installation in detail](#6-installation-in-detail)
7. [Running the scenarios](#7-running-the-scenarios)
8. [The dashboard](#8-the-dashboard)
9. [Live mode: your own traffic](#9-live-mode-your-own-traffic)
10. [Architecture](#10-architecture)
11. [How a decision is made](#11-how-a-decision-is-made)
12. [The mathematics](#12-the-mathematics)
13. [Configuration](#13-configuration)
14. [Project layout](#14-project-layout)
15. [Testing and verification](#15-testing-and-verification)
16. [Troubleshooting](#16-troubleshooting)
17. [Questions and answers](#17-questions-and-answers)
18. [Limits, stated honestly](#18-limits-stated-honestly)
19. [Glossary](#19-glossary)

---

## 1. What is this, in plain words

Think of a navigation app that sends you through a side street because the main road is jammed.

A normal network router is like a navigation app that only looks at a map. It picks the road that looked shortest on the day it was set up and keeps using it, even when that road fills with traffic or starts dropping packets.

This project is a navigation app that looks at the road. It:

1. **Measures** every link in the network all the time (delay, packet loss, how full it is).
2. **Scores** each link with a trained machine learning model.
3. **Proposes** better paths using four different algorithms (Dijkstra, A\*, Ant Colony, Genetic Algorithm).
4. **Tests** the proposals against each other with real probe packets, in a controlled experiment, and runs a proper statistical test (ANOVA) on the results.
5. **Moves the traffic** only when the evidence is strong enough, and then refuses to move it again for 30 seconds so it never flaps back and forth.

The key idea is step 4. Many "smart routing" systems act on a single noisy measurement. This one behaves like a careful scientist: it designs an experiment, collects data, runs the statistics, and only acts on a result it can defend.

---

## 2. Why it exists

Standard routing (for example OSPF, which uses Dijkstra's algorithm) has three weaknesses that matter more as networks get faster and more dynamic, which is exactly the situation 6G networks are expected to be in:

| Weakness | What happens in practice |
|---|---|
| Costs are static | A path chosen because it had the lowest delay at start-up keeps being used while it becomes congested. |
| Loss is invisible to delay | A fast path that drops 15 percent of packets still looks fast, because the packets that arrive are quick. Delay-based routing never leaves it. |
| Decisions come from one sample | Machine learning routers that react to a single reading flap between paths whenever the reading is noisy. |

This engine addresses each one: it measures continuously, it treats loss as a hard constraint, and it demands statistical evidence (and a cool-down period) before changing a path.

---

## 3. What it is for

* **Learning and teaching.** A complete, working example of SDN (software defined networking), machine learning in the control loop, and statistical decision making. Every part is readable.
* **Research.** A reproducible testbed for adaptive routing: you can inject congestion and loss on demand, replay the runs, and read exactly why each decision was taken.
* **Demonstrations.** One click starts a scenario in which you can watch traffic being moved from a congested path to a clean one on a live dashboard.
* **Analysing your own connection.** Live mode shows which servers your computer talks to, which routers sit in between, and whether the engine thinks any alternative path would help.

It is not a replacement for the router in your home or a production routing daemon.

---

## 4. What it achieved

These numbers come from real runs on the testbed. The packets crossed real Linux network links shaped with `tc`, forwarded by Open vSwitch. The reports are in `results/congestion` and `results/loss`.

**Congestion scenario.** At 40 seconds a 14 Mb/s UDP stream starts over a 10 Mb/s link. The engine swaps the traffic to a wider path at about 75 seconds.

| Measured at the receiver | Congested, before the swap | After the swap |
|---|---|---|
| UDP packets lost | 30.13 % | 0.00 % |
| UDP received | 9.81 Mb/s | 14.00 Mb/s |
| UDP jitter | 0.403 ms | 0.079 ms |
| TCP round-trip time | 84.5 ms | 22.7 ms |

**Loss scenario.** A link that is the fastest path (2 ms) starts losing 15 percent of its packets. Delay alone says "keep using it". The engine sees the loss and moves.

| Measured at the receiver | Lossy path | After the swap |
|---|---|---|
| UDP packets lost | 15.05 % | 0.00 % |
| UDP received | 5.10 Mb/s | 6.00 Mb/s |
| TCP round-trip time | 48.9 ms | 22.9 ms |

Read the last row with care. The engine's own probes measured 9.2 ms on the lossy path and 20.5 ms on the new one, so this move stopped the loss and did not shorten the path. The TCP figure for the lossy path includes a stretch of 261 ms readings just before the move. In both scenarios TCP also reported a high round-trip time on the narrow path before any fault (66.8 ms and 80.7 ms).

![The loss run in the dashboard, dark theme](docs/images/dashboard-dark-loss.png)

**Transient scenario (congestion that comes and goes).** The engine swapped away from the congested path at 75 s, noticed that the traffic demand had fallen after the flood ended at about 122 s, and swapped back to the faster path at 149 s, 27 seconds after the congestion ended. It then stayed there through four more tournaments without flapping. This run was done during testing and its folder is not included in the repository.

**Live mode on a home connection.** On the author's Wi-Fi the engine mapped about 50 routers and servers, named and labelled the services in use (YouTube, GitHub, Cloudflare, Microsoft), and predicted 0 percent improvement. This is a correct result, not a failure: from one computer there is normally only one route to each website, so there is nothing to improve on. See [section 9](#9-live-mode-your-own-traffic).

---

## 5. Quick start for Windows

This is the shortest path from nothing to a running demo. It needs Windows 11, an internet connection and about 20 minutes (most of it downloading).

### Step 1. Install Ubuntu inside Windows (once)

Open **PowerShell as Administrator** (right-click Start, "Terminal (Admin)") and run:

### `wsl --install -d Ubuntu`

Restart the computer when asked. Open **Ubuntu** from the Start menu once and choose a username and password. Then close it.

### Step 2. Get the project

If you have Git:

### `git clone https://github.com/oddproblem/Adaptive-runtime.git C:\Adaptive-runtime`

Without Git, download the ZIP from the green "Code" button on the GitHub page and extract it to `C:\Adaptive-runtime`.

Use a folder path **without spaces**.

### Step 3. Install everything and run the demo

Open the folder `C:\Adaptive-runtime` and **double-click `start.bat`**.

A menu appears.

### Type `1` and press Enter

This installs every required package inside Ubuntu, builds the engine and runs the tests. It takes 5 to 15 minutes the first time. When it ends it prints "Installation finished".

Press any key, then:

### Type `3` and press Enter

This starts the demo. Your browser opens at `http://localhost:8090` and shows the network. After about 6 minutes the run ends and the report is written to `results\congestion\report.html`.

That is all. Everything below explains what you just ran.

If something goes wrong, jump to [Troubleshooting](#16-troubleshooting), or type `2` in the menu to check your setup.

---

## 6. Installation in detail

### What you need

| Item | Needed for | Notes |
|---|---|---|
| Windows 11 (or Windows 10 22H2 or newer) with virtualization enabled | everything | The author's machine is Windows 11. |
| WSL 2 with Ubuntu | everything | Tested with Ubuntu 26.04. Other recent Ubuntu versions should work but are untested. |
| About 2 GB of free disk | everything | Packages plus build output. |
| Wireshark with Npcap | live mode only | Provides `tshark.exe` and the packet capture driver. |
| Python 3 for Windows (python.org) | live mode only | Sends the TTL probes using the Windows ICMP API. |
| An administrator account | live mode only | Packet capture on Windows needs it. |

Testbed mode needs only the first three rows.

### A. Install WSL and Ubuntu

In PowerShell as Administrator:

```
wsl --install -d Ubuntu
```

Restart, open Ubuntu once and create your user. To confirm it works:

```
wsl -l -v
```

The Ubuntu row should show version 2.

### B. Get the project

```
git clone https://github.com/oddproblem/Adaptive-runtime.git C:\Adaptive-runtime
```

Keep the path free of spaces and prefer a short one.

### C. Install the packages and build the engine

The easy way is `start.bat`, menu entry `1`. The command-line equivalent is:

```
wsl -u root --cd C:\Adaptive-runtime -- bash ./install.sh
```

The installer does five things and prints each one:

1. Refreshes the Ubuntu package list.
2. Installs `mininet`, `openvswitch-switch`, `tshark`, `iperf3`, `iproute2`, `iputils-ping`, `python3-xgboost`, `python3-pandas`, `python3-sklearn`, `python3-numpy`, `python3-scipy`, `libcurl4-openssl-dev`, `g++`, `cmake` and `make`.
3. Makes sure Open vSwitch is running.
4. Builds the C++ engine into `/root/are_build` (inside Ubuntu, not in your project folder).
5. Runs the unit tests, including a cross-check of the statistics against SciPy.

It is safe to run again. Anything already installed is skipped.

To check the result at any time:

```
wsl -u root --cd C:\Adaptive-runtime -- bash ./start.sh doctor
```

### D. Extra setup for live mode (optional)

Live mode analyses your own computer's traffic and needs two more things on the Windows side.

```
winget install WiresharkFoundation.Wireshark
winget install Python.Python.3.12
```

During the Wireshark installation, let it install **Npcap**. After installing Python, open a new PowerShell window and check `python --version`.

### E. Linux without Windows

On a normal Ubuntu or Debian machine skip WSL and run:

```
git clone https://github.com/oddproblem/Adaptive-runtime.git
cd Adaptive-runtime
sudo bash install.sh
sudo bash start.sh demo
```

Testbed mode should behave the same. This path has not been tested by the author, and live mode is Windows-only because it uses the Windows ICMP API and Npcap.

---

## 7. Running the scenarios

Every scenario builds a fresh virtual network, starts the engine and the dashboard, creates traffic, injects a fault (or lets you inject one), and writes a report.

### From Windows

Double-click `start.bat` and choose from the menu, or use the commands directly:

| Menu | Command | What happens | Time |
|---|---|---|---|
| 3 | `powershell -ExecutionPolicy Bypass -File engine\run_in_wsl.ps1 congestion` | A 14 Mb/s UDP stream floods the narrow fast path. The engine moves traffic to a wide path. | about 6 min |
| 4 | `... run_in_wsl.ps1 loss` | The fastest link starts dropping 15 percent of packets. The engine leaves it. | about 5 min |
| 5 | `... run_in_wsl.ps1 transient` | Congestion appears at 40 s and disappears at 120 s. The engine moves away, then comes back. | about 6 min |
| 6 | `... run_in_wsl.ps1 interactive` | Nothing breaks by itself. You break and repair links with dashboard buttons. | up to 30 min |
| 7 | `... run_in_wsl.ps1 dashboard` | Only the dashboard, to replay finished runs. | until you stop it |

Add `-NoBrowser` to any of them if you do not want the browser to open by itself.

### From inside Ubuntu

```
sudo bash start.sh              # menu
sudo bash start.sh demo         # congestion scenario
sudo bash start.sh loss
sudo bash start.sh transient
sudo bash start.sh interactive
sudo bash start.sh dashboard
sudo bash start.sh doctor       # check the installation
sudo bash start.sh test         # build and run the unit tests
sudo bash start.sh clean        # remove leftovers of a crashed run
```

Then open `http://localhost:8090` in your Windows browser.

### What you will see in the demo

The times are from a real run of the congestion scenario.

| Time | What happens |
|---|---|
| 0 to 5 s | Warm-up. The engine measures each link on the idle network. These measurements become Dijkstra's fixed costs. |
| 3 s | The default path is installed: `s1 - s2 - s6`, the lowest-delay path (2 ms + 2 ms) but only 10 Mb/s wide. |
| 40 s | A 14 Mb/s UDP stream starts. It does not fit in 10 Mb/s, so the queue fills and packets are dropped. |
| about 42 s | The engine notices loss on link `s1-s2` and starts a **tournament**. |
| 42 to 75 s | The tournament. The old path and the challenger path are probed in 10 interleaved rounds (40 probes per round per path), then the statistics are computed. |
| about 75 s | Decision: `HOT-SWAP Dijkstra [s1-s2-s6] -> A* [s1-s3-s6]`. The traffic now uses the 100 Mb/s path. |
| later | A new tournament every 90 s keeps checking. It keeps the current path. |
| 300 s | The run ends. `results/congestion/report.html` is written. |

### Where the results go

Each run writes a folder `results/<scenario>/`:

| File | Content |
|---|---|
| `report.html` | Charts and tables. Open this one. It is self-contained. |
| `report.md` | The same content as text. |
| `report.json` | The same numbers for scripts. |
| `engine.log` | The engine's own log, line by line. |
| `tournaments.jsonl` | One JSON record per tournament: every path, every probe frame, every statistic. |
| `timeline.json` | Link measurements over time, used by the dashboard replay. |
| `status.json` | The engine's last status, refreshed every second while running. |
| `events.jsonl` | The buttons you pressed in interactive mode. |
| `iperf_*.json`, `traffic.json` | What the traffic generators measured at the receivers. |

A run replaces the earlier folder with the same name. To keep one, copy the folder before running the same scenario again.

### Stopping early

Press `Ctrl+C` in the window, or use the stop button in the interactive dashboard. The engine finishes its current probe round, writes the report and exits.

---

## 8. The dashboard

Every scenario starts a web dashboard at **`http://localhost:8090`**. It listens only on your own computer. It is plain HTML, CSS and JavaScript with no external libraries and no build step, it works offline, and it follows your light or dark setting. Everything on it comes from files the engine writes and from the switches' real flow counters.

![The dashboard just after the engine moved traffic, from the recorded congestion run](docs/images/dashboard-after-move.png)

*The recorded `congestion` run, 14 seconds after the move.*

**How to read the network map.** It is drawn like a railway track diagram, and each part of a line is a measurement:

| On the map | Meaning |
|---|---|
| Solid blue line | The path in use. |
| Filled core of a line | How full the link is. |
| Red share of a line | The share of packets the link is losing. |
| Cross ticks | One tick for each millisecond of one-way delay. |
| Orange dashes around a line | A path being tested right now. |
| Line width | Capacity. This one is configured, not measured. |

![The same run during the fault: the path in use is losing packets while the other path is tested](docs/images/dashboard-during-fault.png)

*The same run at 60 s: `s1-s2` is losing packets and `s1-s3-s6` is being tested.*

| Part of the page | What it shows |
|---|---|
| Top line | Which path is in use, whether it is healthy, what changed last, and why. |
| Network | The map above. Drag switches to rearrange it. During a live run, moving marks follow the switches' packet counters. A recording has no packet counters, so nothing moves. |
| Timeline | The path in use, the tournaments, packet loss and round-trip time. For a finished run, drag it, press Play, or press "Replay the move". Loss and round-trip time there are what `iperf3` measured. In a live run they are the engine's link probes. |
| Before and after | Averages before the fault, during it, and after the move. |
| Break and repair the network (interactive scenario) | Start and stop a UDP flood, degrade or repair any link (real packet loss and extra delay), run a tournament, stop the experiment. |
| Tournaments | Every tournament, whether traffic moved, and the reason. Choose one to see what a move needed, the confidence sum against the 0.70 threshold, and the round-by-round measurements. "All figures" has every algorithm's path and the full ANOVA table. |
| Links | Delay (now and over the run), loss, load and the learned weight for every link, plus jitter, start-up delay and free bandwidth where the run saved them. |
| What the engine sees in user traffic | Packets and rates per host from tshark, hops estimated from TTL, TCP ACK round-trip time, wait before the next move, switch rules sent. |

You can open a finished run directly with `http://localhost:8090/?run=congestion`.

### Reading one decision

The engine log and the dashboard show lines like this:

```
A*+ACO+GA vs incumbent: F(1,9)=1.564e+04 p=6.786e-16 p_holm=6.786e-16
eta2p=0.9994 RTT ratio=0.2508 CI[0.2446,0.2572] dG=4.315 constraint=repair -> C=1 PASS
```

| Part | Meaning |
|---|---|
| `F(1,9)`, `p` | Result of the repeated-measures ANOVA on the log of the round-trip times. A tiny p means the two paths clearly differ. |
| `p_holm` | The same p after correction for comparing several challengers at once. It must be below 0.05. |
| `eta2p` | Effect size (partial eta squared). Close to 1 means the difference between paths is large compared with the noise. |
| `RTT ratio` and `CI` | Challenger round-trip time divided by the current path's, with a 95 percent confidence interval. 0.25 means four times faster. |
| `dG` | Difference in Goodness (a combined quality score). Positive means the challenger is better overall. |
| `constraint=repair` | The current path breaks the loss budget (more than 3 percent loss) and the challenger does not, so a slower round-trip time cannot veto the move. |
| `C`, `PASS` | The final confidence score. The engine swaps only if C is above 0.70, the corrected p is below 0.05, and the 30-second dwell timer has expired. |

---

## 9. Live mode: your own traffic

Live mode answers one question: **"If this engine had been routing my computer's traffic, how much better than Dijkstra would it have done?"**

It never changes how your computer routes anything. It only listens and sends probe packets.

### Run it

Double-click `start.bat` and type `8`, or run:

### `powershell -ExecutionPolicy Bypass -File engine\run_live.ps1 -Minutes 30`

Windows asks for administrator permission. Click **Yes**. Packet capture with Npcap needs it. A second window shows progress, and the dashboard opens at `http://localhost:8090/live`.

Now use the computer normally: watch videos, download files, browse. After a minute the dashboard fills with the routers and servers it found. Stop it with `Ctrl+C` in the PowerShell window, or the "stop live run" button.

Options:

| Option | Default | Meaning |
|---|---|---|
| `-Minutes` | 30 | How long to run. |
| `-AccessMbps` | 100 | Your internet plan's speed. Used as the capacity of links beyond your home router. |
| `-Iface` | Wi-Fi | The network adapter to capture. Use `Ethernet` for a cable. |
| `-NoBrowser` | off | Do not open the dashboard automatically. |

### What it does

1. **Capture.** `tshark` on Windows listens on your adapter and streams the packet headers to the engine. Only header fields are read. From them the engine learns the remote address, TTL, round-trip times, retransmissions, the TLS or QUIC server name, and DNS answers. That is how it knows an address is `rr1.googlevideo.com` and labels it YouTube.
2. **Discovery.** Every 5 seconds the engine picks the busiest destinations (up to 8, plus two reference servers) and sends ICMP echo requests with TTL 1, 2, 3, and so on. The router where the TTL runs out answers with "time exceeded", which reveals its address. This is the same trick as `traceroute`. The probes are sent from Windows itself, over IPv4 and IPv6.
3. **One graph.** The routes to all destinations are merged into a single directed graph: your PC, your home router, the ISP, transit networks, content delivery networks.
4. **Link measurement.** The delay of a link is the difference between the round-trip times to its two ends. Loss only counts if it persists on every later hop, because routers rate-limit their "time exceeded" replies and that would otherwise look like loss.
5. **The same engine.** The graph goes through the same pipeline as the testbed: the XGBoost link weights, Dijkstra on start-up delays, A\*, ACO, GA, Goodness and J(P).
6. **Two answers.**
   * **Predicted improvement**, every sweep: the engine's best path against Dijkstra's, weighted by how many bytes you exchanged with each destination in the last 60 seconds.
   * **Verified improvement**, from tournaments: when a destination has a genuine alternative path, the same interleaved probing and ANOVA as the testbed run on it. A path no real route follows cannot be pinged directly, so its round-trip time is composed from real probes along the real routes that cover its parts. Such paths are labelled hypothetical on the dashboard.

### What to expect

On a home connection you will mostly see **0 percent**. There is usually exactly one route from one computer to a given website, so all four algorithms agree and there is nothing to improve. Alternatives appear only where routes towards different servers cross inside the internet, or where load balancers split traffic. When the engine finds two paths that differ only where routers never reply, it reports "indistinguishable by probing, 0 percent verified" rather than inventing a number.

### Be aware

* The engine sends about 50 small probe packets per second while running. Your internet provider may notice, and some routers rate-limit them.
* The folder `results\live_<time>\` contains the addresses of the sites you visited. Do not share it if that matters to you.

---

## 10. Architecture

The design follows the two diagrams in the repository: [architecture.png](architecture.png) and [architecture 2.jpeg](architecture%202.jpeg). The full specification is in [implementation.md](implementation.md).

![Architecture diagram](architecture.png)

### The big picture

```
 +------------------------------------------------------------------------+
 |                         C++17 routing engine                           |
 |                                                                        |
 |  packet capture ----+                                                  |
 |  (tshark -> FIFO)   |                                                  |
 |                     v                                                  |
 |  active ICMP   -> telemetry --> ML link weight (XGBoost regressor)     |
 |  per-link probes    |                    |                             |
 |                     |                    v                             |
 |  OpenFlow port -----+          path algorithms on the measured graph   |
 |  counters                      Dijkstra | A* | Ant Colony | Genetic    |
 |                                          |                             |
 |                                          v                             |
 |                  tournament: interleaved probing of each candidate     |
 |                  (shadow routing, ICMP only, user traffic untouched)   |
 |                                          |                             |
 |                                          v                             |
 |                  Dual-ANOVA  ->  decision layer (C score, dwell timer) |
 +--------------------------------------------|---------------------------+
                                              | OpenFlow 1.3 flow-mods
                                              | (JSON over REST)
                                              v
                      controller (engine/testbed/testbed.py)
                                              |
                                              v
                    Open vSwitch switches s1 ... s6 inside Mininet
```

### The virtual network used by the testbed

```
   h1 -- s1 ====10 Mb/s, 2 ms==== s2 ====10 Mb/s, 2 ms==== s6 -- h2
          \                                               /
           \====100 Mb/s, 5 ms==== s3 ====100 Mb/s, 5 ms=/
            \                       |                    /
             \                     h3                   /
              \====100 Mb/s, 7 ms== s4 == s5 ==========/
                                  (3 links of 100 Mb/s, 7 ms each)

   extra cross-links:  s2 - s3 (50 Mb/s, 3 ms)     s3 - s5 (50 Mb/s, 4 ms)
```

* The path `s1 - s2 - s6` has the lowest delay (4 ms in total) but only 10 Mb/s. **Dijkstra picks it** because it is the cheapest by delay.
* The path `s1 - s3 - s6` has 10 ms of delay but 100 Mb/s. It is the one the engine moves to when the narrow path is overloaded.
* Every switch also has a small "monitor host". The engine sends ICMP between neighbouring monitor hosts to measure each link on its own.
* Hosts `h1`, `h2`, `h3` are the users. The engine decides the path between `h1` and `h2`.

### Components

| Part | File | Role |
|---|---|---|
| Packet ingestion | `engine/src/ingestion.cpp` | Runs `tshark` inside host h1, reads its output through a FIFO, handles empty fields without crashing, tracks per-peer packets, rates, TCP ACK round-trip time, and hops estimated from TTL. |
| ICMP prober | `engine/src/icmp_prober.cpp` | Opens raw ICMP sockets inside the network namespace of a Mininet host, so probes really leave that host and cross the switches. |
| Telemetry | `engine/src/telemetry.cpp` | Measures every link every 2 s (delay, jitter, loss) and reads utilisation from OpenFlow port counters. |
| ML engine | `engine/src/ml_engine.cpp` | Loads the XGBoost regressor through its C API and turns (delay, loss, 1 / bandwidth) into the link weight `W_link`. |
| Algorithms | `engine/src/algorithms.cpp` | Dijkstra, A\*, Ant Colony Optimisation, Genetic Algorithm. |
| Goodness and cost | `engine/src/goodness.cpp` | The path cost J(P) and the Goodness score. |
| Probing | `engine/src/probing.cpp` | The interleaved experiment with shadow routing. Installs temporary ICMP-only rules, with an automatic rollback if anything fails. |
| Statistics | `engine/src/anova.cpp` | Micro-variance, repeated-measures ANOVA, Holm correction, confidence intervals, with exact F and t distributions. |
| Decision | `engine/src/decision.cpp` | The confidence score, the loss constraint and the dwell timer. |
| SDN client | `engine/src/sdn.cpp` | Builds OpenFlow 1.3 flow-mods in the Ryu `ofctl_rest` JSON format. Hot swap is make-before-break. |
| Orchestrator | `engine/src/engine.cpp` | The main loop: triggers, tournaments, decisions, status file. |
| Controller | `engine/testbed/testbed.py` | A Ryu-compatible REST controller that programs Open vSwitch with `ovs-ofctl`, builds the Mininet topology, runs traffic generators and applies link shaping. |
| Experiment runner | `engine/testbed/run_experiment.py` | Runs a scenario end to end and writes the results. |
| Report | `engine/testbed/make_report.py` | Builds `report.html` and `report.md`. |
| Dashboard | `engine/dashboard/server.py`, `index.html`, `live.html` | A standard-library Python server, two web pages, and the style, script and font they share in `assets/`. |
| Live mode | `engine/src/live_*.cpp`, `netmap.cpp`, `winprobe.cpp`, `engine/live/winprobe.py` | Capture, route discovery and analysis of real traffic. |
| Model | `engine/models/v3/` | The trained regressor, its scaler and the normalisation statistics. |
| Training | `engine/ml/train_regressor.py` | Trains the regressor from `network_dataset_raw.csv`. |

### Why the controller is not Ryu

The Ubuntu package for the Ryu fork (`python3-os-ken`) ships without its controller applications, and Ryu does not run on the Python version used here. The controller in `testbed.py` therefore implements the same REST interface as Ryu's `ofctl_rest` (`/stats/flowentry/add`, `/stats/flowentry/delete`, `/stats/port/<dpid>`, `/stats/flow/<dpid>`) and pushes rules over OpenFlow 1.3. The engine speaks only that interface, so pointing it at a real Ryu with `ofctl_rest` needs no engine change, except for the topology call which Ryu provides in a different format.

### Live mode architecture

```
   Windows                                         WSL2 (Ubuntu)
   ---------------------------                     -----------------------------------
   tshark.exe on Wi-Fi  --- pipe --->  FIFO  --->  live_capture   (hosts, apps, rates)
                                                        |
   winprobe.py (Windows ICMP API)                       v
   TTL-limited echoes, IPv4+IPv6  <--- JSON lines ---  netmap       (routers, links)
                                       over stdio       |
                                                        v
                                                   the same algorithms, Goodness,
                                                   ANOVA and decision layer
                                                        |
                                                        v
                                                   status.json  ->  dashboard /live
```

The probes are sent from Windows because the WSL2 network is a private NAT with no IPv6 and one extra hop.

---

## 11. How a decision is made

A **tournament** starts when something changes, or on a timer.

**Triggers**

* Loss above 3 percent or utilisation above 85 percent on a link of the active path.
* The passive round-trip time measured by tshark doubles.
* The offered traffic falls to half of what it was at the last decision (this is what notices that congestion has gone, so the engine can come back).
* A periodic check every 90 seconds.
* A manual request from the dashboard.

**The tournament**

1. Dijkstra, A\*, ACO and GA each compute a path on the measured graph. Algorithms that agree on a path share one candidate.
2. Each distinct path becomes an **arm** (the path in use is the incumbent arm).
3. The probes are **interleaved**: in every round each arm gets one frame (5 blocks of 8 ICMP echoes), and the order rotates each round. Any change in the network during the experiment hits all arms alike and cancels out in the paired statistics. 10 rounds make 400 probes per arm.
4. **Shadow routing:** the rules that steer probes match ICMP only, so the experiment never moves real user traffic.
5. A block counts only if at least 3 replies came back.
6. **Dual-ANOVA** on the logarithm of the round-trip times: variance inside blocks and between blocks, then a repeated-measures ANOVA across rounds (each round is one subject, so drift shared inside a round is removed), then Holm correction, effect size and a 95 percent confidence interval of the difference.
7. **Decision.** The confidence score is combined from effect size, the confidence interval and the Goodness difference. The engine swaps only if all three conditions hold: C above 0.70, corrected p below 0.05, dwell timer expired.

**Feasibility comes first.** A path whose probe loss is significantly above 3 percent (Wilson 95 percent lower bound) or whose mean round-trip time exceeds 150 ms can never win. If the path in use is infeasible and the challenger is clearly within budget, a slower round-trip time cannot veto the move. Without this rule a fast but lossy path would never be left, because loss does not show up in the delay of the packets that survive.

**Anti-flapping.** After a swap the engine refuses another one for 30 seconds, and a swap needs strong evidence, so noise cannot make it oscillate.

**Demand awareness.** Goodness uses the bandwidth the traffic can actually use: `min(bottleneck bandwidth, 2 x measured demand)`. A 10 Mb/s path carrying 2 Mb/s of traffic is not penalised against a 100 Mb/s path. This is what lets the engine return to the faster path after congestion ends.

---

## 12. The mathematics

All inputs are converted to z-scores using statistics from the training dataset (`engine/models/v3/normalization.json`) so that milliseconds, ratios and megabits can be added together.

**Path aggregates**

| Quantity | Formula |
|---|---|
| Delay(P) | sum of the link delays |
| Loss(P) | 1 minus the product of (1 - loss) over the links |
| BottleneckBW(P) | minimum over the links of capacity x (1 - utilisation) |
| Efficiency(P) | product of (1 - loss) over the links |
| Throughput(P) | BottleneckBW(P) x Efficiency(P) |
| Hops(P) | number of links |

**Cost minimised by ACO and GA**

```
J(P) = Wd * z(Delay) + Wl * z(Loss) + Wb * z(1 / BottleneckBW) + Wh * z(Hops)
```

**Goodness** (maximised, computed from the measured probe results of each path)

```
G = W_hops * z(Hops) + W_bw * z(Bandwidth) + W_latency * z(Latency) + W_tp * z(Throughput)
```

with Latency the measured mean round-trip time, Efficiency the measured delivery ratio and Throughput = Bandwidth x Efficiency.

**The four algorithms**

| Algorithm | What it does |
|---|---|
| Dijkstra | The default protocol. Shortest path on the link delays measured at start-up. Fixed costs, like OSPF. Optimal for that cost but blind to load. |
| A\* | Shortest path on the live learned weight `W_link`, with an admissible heuristic (hop distance x smallest weight). |
| ACO | Ants walk the graph guided by pheromone and 1 / `W_link`. Each walk is scored with J(P). |
| GA | A population of loop-free paths is evolved by crossover and mutation under J(P). |

ACO and GA optimise J(P) directly. J(P) contains a minimum (bandwidth) and a product (loss), which a single additive shortest-path search cannot represent.

**Confidence**

```
C = 0.40 * eta2_partial + 0.35 * s_ci + 0.25 * s_g
```

* `s_ci` is +1 to -1 from the confidence interval of the paired difference in log10 round-trip time. It is positive only when the whole interval says the challenger is faster.
* `s_g` is the Goodness difference clamped to the range -1 to +1.
* Swap if `C > 0.70`, Holm p `< 0.05` and the dwell timer has expired.

**The learned weight.** An XGBoost **regressor** (no classifier) maps the normalised delay, loss and inverse bandwidth of a link to `W_link`, a cost from 0 (perfect) to 100 (unusable). Its training target is `100 - score` from the dataset. The dataset's scenario category labels are deliberately not used anywhere.

---

## 13. Configuration

The testbed engine reads `engine/config/engine_v3.json`. The live engine reads `engine/config/live.json`. Every value has a sensible default.

### engine_v3.json

| Key | Default | Meaning |
|---|---|---|
| `probe_src`, `probe_dst` | `h1`, `h2` | The host pair whose path is decided. |
| `duration_s` | 300 | How long the engine runs (the scenario scripts override it). |
| `telemetry_period_s` | 2.0 | Seconds between link measurement sweeps. |
| `warmup_sweeps` | 5 | Idle sweeps used for Dijkstra's fixed costs. |
| `tournament_period_s` | 90 | Periodic tournament interval. |
| `trigger_cooldown_s` | 15 | Minimum gap between tournaments. |
| `trigger_loss`, `trigger_util` | 0.03, 0.85 | Link loss and utilisation that start a tournament. |
| `trigger_rtt_factor` | 2.0 | Passive round-trip time growth that starts one. |
| `goodness_demand_headroom` | 2.0 | Usable bandwidth = this x measured demand. `0` uses raw bottleneck bandwidth. |
| `cost_weights` | Wd 1, Wl 1, Wb 1, Wh 0.3 | Weights of J(P). |
| `goodness_weights` | W_hops -0.5, W_bw 1, W_latency -1, W_tp 1 | Weights of Goodness. |
| `decision.threshold` | 0.70 | Confidence needed to swap. |
| `decision.alpha` | 0.05 | Significance level after Holm correction. |
| `decision.dwell_s` | 30 | Seconds after a swap during which no other swap is allowed. |
| `decision.loss_budget` | 0.03 | Largest acceptable probe loss. |
| `decision.rtt_budget_ms` | 150 | Largest acceptable mean round-trip time. |
| `probe.frames`, `blocks`, `pings` | 10, 5, 8 | Rounds, blocks per frame, echoes per block. |

### live.json (additions and differences)

| Key | Default | Meaning |
|---|---|---|
| `iface` | `Wi-Fi` | Adapter name. |
| `anchors` | Google DNS, v4 and v6 | Reference destinations probed even without traffic. |
| `sweep_period_s` | 5 | Seconds between probe sweeps. |
| `max_destinations` | 8 | How many of the busiest destinations are analysed. |
| `min_bytes60` | 20000 | Bytes in the last minute for a host to count as busy. |
| `access_mbps` | 100 | Capacity assumed beyond your router. |
| `max_ttl` | 24 | Deepest hop probed. |
| `probes_per_ttl` | 2 | Echoes per hop per sweep. |
| `probe_timeout_ms` | 1000 | How long to wait for a reply. |

---

## 14. Project layout

```
Adaptive-runtime/
  start.bat                  Windows menu. Double-click this.
  start.sh                   Linux / WSL menu and commands.
  install.sh                 One-time installer (packages, build, tests).
  README.md                  This file.
  implementation.md          The design specification the engine follows.
  architecture.png           Architecture diagram.
  architecture 2.jpeg        Architecture diagram (second version).
  issues.md                  An audit report and the status of each finding.
  network_dataset_raw.csv    The dataset the regressor is trained on (3,500 rows).
  routing_benchmark_3500.csv, real_benchmark.csv
                             Earlier benchmark tables. Not used by the V3 engine.
  results/                   Output of runs. Two reference runs are included.
  engine/
    src/, include/           C++17 engine.
    tests/                   Unit tests and the SciPy cross-check.
    ml/train_regressor.py    Trains the link-weight regressor.
    models/v3/               Trained model, scaler, normalisation statistics.
    config/                  engine_v3.json, live.json.
    testbed/                 Controller, topology, scenario runner, report builder.
    dashboard/               Dashboard server, the two web pages, shared assets.
    live/winprobe.py         Windows probe helper for live mode.
    scripts/                 run.sh, run_live.sh (called by the launchers).
    run_in_wsl.ps1           Windows launcher for the testbed scenarios.
    run_live.ps1             Windows launcher for live mode.
    README.md                A deeper technical description.
    third_party/             nlohmann/json (MIT licence).
```

---

## 15. Testing and verification

### Run the tests

```
wsl -u root --cd C:\Adaptive-runtime -- bash ./start.sh test
```

This builds the engine and runs the unit tests. They check, among other things:

* the exact F-distribution tail, the t critical value and the repeated-measures ANOVA, cross-checked against SciPy by `engine/tests/check_stats.py`;
* the path algorithms on a small graph (Dijkstra and A\* take the short path, ACO and GA take the wide one);
* bottleneck = minimum over links, and throughput = bandwidth x efficiency;
* the Goodness formula;
* the decision layer: a lossy path is repaired even with equal latency, a lossy challenger is rejected, a slower challenger on a clean network is rejected, a significant p-value with a negligible effect does not swap;
* the tshark line parser, including empty fields and IPv6 addresses.

The dashboard has its own check, which needs neither root nor Mininet. It starts the server on a free port and tests the pages, the API, the access checks and the two recorded runs:

```
python3 engine/dashboard/selftest.py --recorded
```

### What has been exercised end to end

* The congestion, loss and transient scenarios on the real testbed.
* The interactive scenario driven through the dashboard API, including the access checks that reject forged requests.
* The OpenFlow strict delete (a flow with the same match and a different priority survives).
* Live mode on a real Wi-Fi connection: Windows capture, IPv4 and IPv6 probing, route discovery, tournaments, clean shutdown.

### What has not

* Native Linux (outside WSL) has not been tried.
* Live mode on an Ethernet adapter has not been tried.
* Only one ISP and one home network have been observed in live mode.

---

## 16. Troubleshooting

| Symptom | Cause and fix |
|---|---|
| `'wsl' is not recognized` | WSL is not installed. Run `wsl --install -d Ubuntu` in an administrator PowerShell and restart. |
| Menu entry 1 fails at "Open vSwitch does not answer" | Run `wsl -u root -- service openvswitch-switch start`, then try again. |
| `BUILD FAILED` | A package is missing. Run menu entry 1 again, then entry 2 to see which one. |
| `libxgboost not found` | `wsl -u root -- apt-get install -y python3-xgboost`, then build again. |
| The browser shows "This site can't be reached" | The run has not reached the dashboard yet (wait 20 seconds) or has ended. For a finished run use menu entry 7. If `localhost` does not work, run `wsl hostname -I` and use that address with `:8090`. |
| `Address already in use` (port 8090 or 8080) | An earlier run is still alive. Clean up with `wsl -u root --cd C:\Adaptive-runtime -- bash ./start.sh clean`. |
| A scenario starts and immediately fails | A crashed earlier run left virtual interfaces behind. Run `wsl -u root --cd C:\Adaptive-runtime -- bash ./start.sh clean`. |
| `$'\r': command not found` | A script got Windows line endings. The repository's `.gitattributes` prevents this on a normal clone. If you edited a script in Notepad, fix it with `sed -i 's/\r$//' file.sh` inside Ubuntu. |
| PowerShell says scripts are disabled | Use `start.bat`, or put `-ExecutionPolicy Bypass` in front of `-File`, exactly as in the commands above. |
| Strange errors with a path | Move the project to a folder without spaces, such as `C:\Adaptive-runtime`. |
| Live mode: nothing happens after the UAC prompt | Read `%TEMP%\are_live_launcher.log` and `%TEMP%\are_tshark.err`. |
| Live mode: "tshark not found" | Install Wireshark (`winget install WiresharkFoundation.Wireshark`). |
| Live mode: dashboard says "No packets from tshark" | The capture is not running. Check that Npcap is installed and the adapter name matches (`-Iface`). Run `tshark -D` in PowerShell to list adapters. |
| Live mode: improvement is always 0 percent | Normal on a home connection. See [section 9](#9-live-mode-your-own-traffic). |
| The tshark error log mentions a "Dissector bug" | A known Wireshark warning on one unusual packet. It does not affect the capture. |

To remove everything a crashed run left behind, from Ubuntu:

```
sudo bash start.sh clean
```

---

## 17. Questions and answers

**Does it change how my computer or my internet works?**
In testbed mode, no. The network it controls is virtual and lives inside Ubuntu. In live mode, no. It only listens and sends small probe packets.

**Is it safe to run?**
The testbed creates virtual network interfaces and traffic shaping rules inside WSL, which `start.sh clean` removes. The dashboard listens only on your own computer, and actions that change anything need a one-time token that only the dashboard page itself can read, so a malicious web page cannot press its buttons.

**Why do I see names like `A*+ACO+GA` in the log?**
When several algorithms choose the same path, the engine merges them into one candidate, so it never wastes probes comparing a path with itself. `A*+ACO+GA` means those three algorithms agreed on one path.

**Why does the engine sometimes keep the path although a challenger is faster?**
Faster is only one of three things it checks. The challenger also needs a large enough effect size, a confidence interval that clearly excludes "no difference", a good enough Goodness score, and the loss budget must hold. The dashboard's decision panel states which part failed.

**Why is the machine learning model not more important?**
The model supplies the link weight used by A\* and by the starting point of ACO. The decision to swap is made by the probes and the statistics, not by the model. The honest summary of the model is in the next section.

**Can I use my own topology?**
The topology is defined in `engine/testbed/testbed.py` (the `mesh` entry). Add a new entry with your switches, links, bandwidths and delays, and the engine will pick it up from the controller's topology call.

**Can I use my own model?**
Yes. Run `python3 engine/ml/train_regressor.py --help` to see the options. It writes the four files the engine loads into `engine/models/v3/`.

---

## 18. Limits, stated honestly

* **The controller is Ryu-compatible, not Ryu.** See the architecture section for the reason.
* **Link capacity is configured.** Utilisation and available bandwidth are measured, but the capacity of a link is taken from the topology description, as an interface speed would be. On the real internet per-link capacity cannot be measured, so live mode uses the Wi-Fi speed Windows reports and a number you give with `-AccessMbps`.
* **The learned weight is weak below 10 ms.** The dataset's quality score is at least 98 for every scenario with a delay under 10 ms, so the model correctly learns that all such links are equally good, and `W_link` is close to zero for them. Inside the testbed, where most links are under 10 ms, the model therefore contributes little to the choice between fast links. The model's held-out R squared is 0.997, which is high mostly because the dataset's score is almost a function of loss and delay (inverse bandwidth carries about 0.4 percent of the importance). Treat `W_link` as a learned cost, not as a physical measurement.
* **One probe pair decides.** The path between `h1` and `h2` is measured and decided. Other host pairs follow their algorithm's path without being tested.
* **Live mode predicts, it does not route.** A "would switch" decision in live mode is virtual. A path that no real route follows is measured by adding up real probes along the pieces of real routes, which is an estimate, not a measurement of a packet that took that path.
* **Routers rate-limit ICMP.** Deep routers answer TTL probes slowly and sometimes not at all. The engine detects this, says so, and makes no decision rather than using placeholder numbers.
* **Platforms.** Tested on Windows 11 with WSL2 and Ubuntu 26.04 only.
* **No licence has been chosen yet.** Until one is added, the usual default of "all rights reserved" applies. Ask the author before reusing the code.

---

## 19. Glossary

| Term | Meaning |
|---|---|
| ACO | Ant Colony Optimisation. A path search inspired by ants following pheromone trails. |
| ANOVA | Analysis of variance. A statistical test of whether groups of measurements really differ. |
| Arm | One candidate path in a tournament. |
| Dijkstra | The classic shortest-path algorithm. Here it uses fixed costs measured at start-up and stands for "normal routing". |
| Dwell timer | The pause after a swap during which no further swap is allowed. |
| FIFO | A named pipe. A file that one program writes to and another reads from, in order. |
| Flow-mod | An OpenFlow message that adds or removes a forwarding rule in a switch. |
| GA | Genetic Algorithm. A path search that evolves a population of paths. |
| Goodness | A combined quality score of a path from hops, bandwidth, latency and throughput. |
| Hot swap | Changing the path of live traffic without interrupting it (the new rules are installed before the old ones are removed). |
| Holm correction | A way of keeping the false-alarm rate at 5 percent when several comparisons are made at once. |
| Incumbent | The path currently in use. |
| J(P) | The cost of a path, built from delay, loss, bandwidth and hop count. Lower is better. |
| Mininet | Software that builds a virtual network of hosts and switches on one computer. |
| OpenFlow | The protocol with which a controller programs the forwarding rules of switches. |
| Open vSwitch | A software switch that speaks OpenFlow. |
| RTT | Round-trip time. How long a packet takes to go to a host and back. |
| SDN | Software defined networking. Network behaviour controlled by software through a controller. |
| Shadow routing | Steering only the probe packets (ICMP) onto a path under test, while real traffic stays where it is. |
| tshark | The command-line version of Wireshark. It reads packets from a network interface. |
| TTL | Time to live. A counter in every packet that is reduced at each router. The router where it reaches zero reveals itself, which is how route discovery works. |
| `W_link` | The learned cost of a single link, from 0 (perfect) to 100 (unusable). |
| XGBoost | A machine learning library for regression and classification with decision trees. Only its regression is used here. |

---

The engine was built to the design in `implementation.md`. A deeper technical description is in [engine/README.md](engine/README.md).

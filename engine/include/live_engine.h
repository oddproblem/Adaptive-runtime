// live_engine.h - live mode: the engine on the PC's real network.
//
// Nothing is rerouted. The engine
//   1. ingests the PC's real traffic (tshark on Windows Wi-Fi -> FIFO),
//   2. picks the busiest remote hosts and sends real TTL-limited probes
//      towards them (WinProbe), discovering routers and measuring each link,
//   3. builds the merged directed graph and runs the same pipeline as on
//      Mininet: XGBoost W_link, Dijkstra (static start-up delays), A* (W_link),
//      ACO / GA (J(P)), Goodness, Dual-ANOVA tournaments and the decision layer,
//   4. reports, per destination and traffic-weighted, how much better the
//      engine's choice is than Dijkstra:
//        predicted - from the measured link state (every sweep)
//        verified  - from an interleaved probe campaign + RM-ANOVA, where a
//                    hypothetical path's RTT is composed from real probes
//                    along the real routes that cover it (netmap.h).
#pragma once

#include <atomic>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "algorithms.h"
#include "decision.h"
#include "goodness.h"
#include "live_capture.h"
#include "ml_engine.h"
#include "netmap.h"
#include "probing.h"
#include "topology.h"
#include "winprobe.h"

namespace are {

extern std::atomic<bool> g_stop_requested;

struct LiveConfig {
    std::string model = "models/v3/regressor.json";
    std::string scaler = "models/v3/scaler_regressor.json";
    std::string normalization = "models/v3/normalization.json";
    std::string results_dir = "results/live";
    std::string fifo = "/tmp/are_live_tshark";
    std::string python = "/mnt/c/Python314/python.exe";
    std::string winprobe = "live/winprobe.py";    // relative to engine/
    std::string iface = "Wi-Fi";
    std::vector<std::string> local_ips;
    std::vector<std::string> anchors;              // probed even without traffic
    double duration_s = 1800;
    double sweep_period_s = 5;
    int warmup_sweeps = 3;
    int max_destinations = 8;
    double min_bytes60 = 20000;
    size_t max_routes = 40;
    double access_mbps = 100;
    double tournament_period_s = 90, trigger_cooldown_s = 20;
    int max_ttl = 24, probes_per_ttl = 2, probe_timeout_ms = 1000;
    double probe_gap_ms = 3;
    CostWeights cost;
    GoodnessWeights goodness;
    DecisionConfig decision;
    ProbeConfig probe;
    static LiveConfig load(const std::string& path);
};

class LiveEngine {
public:
    explicit LiveEngine(LiveConfig cfg);
    int run();

private:
    struct DestState {
        Algo pick = Algo::Dijkstra;
        Path pick_path;
        std::unique_ptr<DecisionLayer> dl;
        std::string verified = "null";      // JSON
        int tests = 0;
        double last_test = -1e9;
        bool alt_announced = false;
        double tracked_since = -1;
        int distinct = 0;                    // distinct paths among the 4 algorithms
        double weight = 0;                   // bytes in the last 60 s
    };

    void log(const std::string& s);
    void sweepLoop();
    std::vector<std::string> chooseTargets(const std::map<std::string, RemoteStats>& snap);
    void exportGraph(const std::map<std::string, RemoteStats>& snap);
    void analyze(const std::map<std::string, RemoteStats>& snap);
    std::string checkTrigger(std::string& dst);
    void tournament(const std::string& reason, const std::string& dst);
    bool composite(std::vector<Arm>& arms, const std::vector<std::vector<Segment>>& plans,
                   const std::function<bool(int, int, bool)>& progress);
    void writeStatus(const std::string& phase);
    void writeMeta(bool live);
    std::string nameOf(const std::string& ip, const std::map<std::string, RemoteStats>& snap) const;

    LiveConfig cfg_;
    Normalization norm_;
    std::unique_ptr<PathEvaluator> eval_;
    std::unique_ptr<LinkWeightModel> model_;
    WinProbe wp_;
    std::unique_ptr<LiveCapture> cap_;
    std::unique_ptr<NetMap> map_;
    Topology topo_;
    std::unique_ptr<Router> router_;

    std::mutex state_mtx_;                 // tracked_, dest_, analysis_, rdns_
    std::vector<std::string> tracked_;
    std::map<std::string, DestState> dest_;
    std::string analysis_ = "{}";          // JSON: destinations + improvement
    std::map<std::string, std::string> rdns_;
    std::set<std::string> rdns_asked_;
    std::string wlan_ = "{}";

    std::atomic<bool> running_{false};
    std::thread sweep_th_;
    double t_start_ = 0, wall_start_ = 0, last_tournament_end_ = -1e9, last_periodic_ = -1e9;
    int tournaments_ = 0, swaps_ = 0;
    std::string last_summary_ = "{}", campaign_ = "{}";
    std::ofstream log_, tour_, timeline_;
    std::mutex log_mtx_, status_mtx_;
};

}  // namespace are

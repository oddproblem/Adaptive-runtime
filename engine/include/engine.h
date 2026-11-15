// engine.h - orchestrator wiring telemetry, ML, algorithms, probing,
// Dual-ANOVA, decision and SDN integration (architecture 2.jpeg).
#pragma once

#include <atomic>
#include <fstream>
#include <memory>
#include <string>

#include "algorithms.h"
#include "decision.h"
#include "goodness.h"
#include "http_client.h"
#include "ingestion.h"
#include "ml_engine.h"
#include "probing.h"
#include "sdn.h"
#include "telemetry.h"
#include "topology.h"

namespace are {

// Set by SIGINT/SIGTERM; the engine finishes the current frame and exits cleanly.
extern std::atomic<bool> g_stop_requested;

struct EngineConfig {
    std::string api = "http://127.0.0.1:8080";
    std::string model = "models/v3/regressor.json";
    std::string scaler = "models/v3/scaler_regressor.json";
    std::string normalization = "models/v3/normalization.json";
    std::string probe_src = "h1", probe_dst = "h2";
    std::string results_dir = "results/run";
    std::string fifo = "/tmp/tshark_stream";
    double duration_s = 300;
    double telemetry_period_s = 2.0;
    int warmup_sweeps = 5;
    double tournament_period_s = 90;
    double trigger_cooldown_s = 15;
    double trigger_loss = 0.03, trigger_util = 0.85, trigger_rtt_factor = 2.0;
    // Goodness uses min(bottleneck bandwidth, headroom x measured demand) as the
    // bandwidth of a path: capacity beyond what the traffic can use is not a
    // benefit. 0 disables it (raw bottleneck bandwidth, as in the spec text).
    double demand_headroom = 2.0;
    CostWeights cost;
    GoodnessWeights goodness;
    DecisionConfig decision;
    ProbeConfig probe;
    static EngineConfig load(const std::string& path);
};

class Engine {
public:
    explicit Engine(EngineConfig cfg);
    int run();

private:
    void log(const std::string& s);
    void writeStatus(const std::string& phase);
    std::string checkTrigger();
    void tournament(const std::string& reason);
    void installBaseline();
    double demandMbps();             // measured h1->h2 offered load (tshark); 0 if idle
    bool swapTo(Algo algo, const Path& probe_path);   // false: flow install failed, rolled back

    EngineConfig cfg_;
    HttpClient http_;
    Topology topo_;
    Normalization norm_;
    std::unique_ptr<PathEvaluator> eval_;
    std::unique_ptr<LinkWeightModel> model_;
    std::unique_ptr<SdnController> sdn_;
    std::unique_ptr<LinkTelemetry> telemetry_;
    std::unique_ptr<Ingestion> ingestion_;
    std::unique_ptr<IcmpProber> prober_;
    std::unique_ptr<Router> router_;
    DecisionLayer decision_;

    Algo active_algo_ = Algo::Dijkstra;
    Path active_path_;
    uint64_t active_cookie_ = 0;     // 0 = baseline only
    double t_start_ = 0, last_tournament_end_ = -1e9, last_periodic_ = -1e9;
    double passive_ref_ms_ = -1;     // passive ACK-RTT level at the last decision
    double last_demand_ = -1;        // measured demand at the last decision (Mb/s)
    int tournaments_ = 0, swaps_ = 0;
    std::string last_summary_ = "{}";
    std::string campaign_ = "{}";    // live probing progress (JSON)
    std::ofstream log_, tour_;
};

}  // namespace are

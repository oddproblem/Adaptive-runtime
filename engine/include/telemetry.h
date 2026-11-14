// telemetry.h - active per-link measurement + OpenFlow port counters + ML weights.
//
// Every switch has a tiny monitor host m<k>. For link a-b the engine sends
// real ICMP from m_a to m_b, steered by 0x10 flows across exactly that link:
//    one-way delay  = RTT / 2      (attachment links are 0 ms / 1 Gb/s)
//    one-way loss   = 1 - sqrt(1 - round_trip_loss)
//    jitter         = std(RTT) / 2
// Utilisation comes from OpenFlow port tx_bytes deltas (GET /stats/port).
// After each sweep the XGBoost regressor turns (delay, loss, 1/avail_bw)
// into W_link for every link. Values are EMA-smoothed (alpha below).
#pragma once

#include <atomic>
#include <map>
#include <memory>
#include <thread>

#include "http_client.h"
#include "icmp_prober.h"
#include "ml_engine.h"
#include "topology.h"

namespace are {

class LinkTelemetry {
public:
    LinkTelemetry(Topology& topo, const HttpClient& http, LinkWeightModel& model,
                  int pings_per_link = 10, double alpha = 0.4);
    ~LinkTelemetry();

    void sweep();                  // one full measurement pass (blocking)
    void start(double period_s);   // background loop
    void stop();
    int sweeps() const { return sweeps_; }
    // freeze current delays as the static costs of the baseline protocol
    void captureBaseline();

private:
    void portStats();
    Topology& topo_;
    const HttpClient& http_;
    LinkWeightModel& model_;
    int pings_;
    double alpha_;
    std::map<std::string, std::unique_ptr<IcmpProber>> probers_;   // per monitor host
    std::atomic<bool> running_{false};
    std::thread th_;
    std::atomic<int> sweeps_{0};
};

}  // namespace are

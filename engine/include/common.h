// common.h - shared types for the V3 adaptive routing engine (Linux / Mininet).
#pragma once

#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace are {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

inline double now_s() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// Routing algorithms the engine can run. Dijkstra is the baseline protocol.
enum class Algo { Dijkstra = 0, AStar = 1, ACO = 2, GA = 3 };
constexpr int kNumAlgos = 4;
const char* algoName(Algo a);

// A user/probe host attached to one switch port.
struct Host {
    std::string name;   // h1
    std::string ip;     // 10.0.0.1
    std::string mac;
    std::string sw;     // s1
    int sw_port = -1;   // port on sw facing the host
    int pid = -1;       // pid of the Mininet host shell (its netns)
};

// Live, measured state of one undirected switch-switch link.
struct LinkState {
    std::string a, b;          // switch names
    int port_a = -1, port_b = -1;
    // IP hops this link stands for (1 in Mininet; >1 in live mode when routers
    // in between never answered a probe)
    int span = 1;
    // provisioned capacity (inventory, like an interface speed)
    double capacity_mbps = 0.0;
    // measured by active per-link ICMP telemetry (EMA)
    double delay_ms = kNaN;    // one-way
    double jitter_ms = 0.0;
    double loss = 0.0;         // one-way loss ratio
    int    samples = 0;
    // measured from OpenFlow port counters
    double util = 0.0;         // [0,1] of capacity, max of both directions
    double tx_bytes_a = -1, tx_bytes_b = -1, last_stats_t = -1;
    // ML output
    double w_link = kNaN;
    // baseline (idle-time) delay used by the static Dijkstra protocol
    double base_delay_ms = kNaN;

    double availBwMbps() const {
        double u = std::min(std::max(util, 0.0), 0.99);
        return capacity_mbps * (1.0 - u);
    }
};

using Path = std::vector<std::string>;   // switch names, ingress -> egress

std::string pathStr(const Path& p);

}  // namespace are

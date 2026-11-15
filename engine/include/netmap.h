// netmap.h - discovers and measures the real network around the PC.
//
// Every sweep sends TTL-limited ICMP echoes (1, 2, 3, ... hops) towards each
// tracked destination. The router where the TTL runs out answers "time
// exceeded", so each destination yields a route: pc -> home router -> ISP ->
// ... -> destination. Routes towards different destinations are merged into
// one directed graph (nodes = IP addresses). A path through that graph that
// no real route follows is hypothetical: the PC cannot force traffic onto it.
//
// Link measurements (per sweep, per route r containing link u -> v):
//   contribution c = RTT_r(v) - RTT_r(u)       (RTT_r(pc) = 0)
//     both RTTs come from probes towards the same destination, so they share
//     the forward route up to u; c is the extra round-trip time the link adds.
//   one-way delay   = max(0, c) / 2             (EMA over sweeps)
//   jitter          = mean |c - EMA(c)| / 2
//   loss: routers rate-limit "time exceeded", so only loss that persists to
//     every later hop counts: L_k = 1 - max_{j>=k} s_j (s_j = reply ratio at
//     hop j); link loss = (L_v - L_u) / (1 - L_u).
// Destinations that never answer echo get a last link from their last
// answering router whose contribution is the passive TCP handshake RTT
// (tshark) minus the RTT to that router.
#pragma once

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common.h"
#include "live_capture.h"
#include "winprobe.h"

namespace are {

struct HopRec {
    long replies = 0;
    double rtt_ema = kNaN, rtt_min = kNaN, last_rtt = kNaN;
    long last_sweep = -1;
};

struct RouteRec {
    std::string dst;
    int family = 4;
    int dest_ttl = -1;                 // smallest TTL that got the echo reply
    int last_resp_ttl = 0;             // deepest TTL that ever answered
    int dest_miss = 0;                 // consecutive sweeps without an echo reply
    std::map<int, std::map<std::string, HopRec>> hops;   // ttl -> responder -> stats
    std::map<int, double> succ_ema;    // reply ratio per TTL (any responder)
    long sweeps = 0;
    double last_probe_t = 0;
    bool reached() const { return dest_ttl > 0; }
    // positions (TTLs) with a responder, up to the destination
    std::vector<int> positions() const;
    // responders at a TTL that carry >= 10% of its replies
    std::vector<std::string> responders(int ttl) const;
    std::string primary(int ttl) const;      // most-replying responder
};

struct EdgeRec {
    std::string u, v;
    int span = 1;
    double contrib_ema = kNaN;          // ms of RTT the link adds (signed)
    double delay_ms = kNaN, jitter_ms = 0, loss = 0;
    double base_delay_ms = kNaN;        // frozen start-up delay (Dijkstra cost)
    int samples = 0;
    bool tail = false;                  // last link to a destination that ignores echo
    bool estimated = false;             // no same-sweep sample yet: from per-router minimum RTTs
    std::map<std::string, std::pair<int, int>> route_ttl;   // dst -> (ttl of u, ttl of v)
    double traffic_mbps = 0, capacity_mbps = 0, util = 0, w_link = kNaN;
    double last_update = 0;
};

// one measured piece of a (possibly hypothetical) path
struct Segment {
    std::string route_dst;              // probes are aimed at this destination
    int ttl_start = 0, ttl_end = 0;     // 0 = the PC itself
    std::string node_start, node_end;
    bool end_echo = false;              // node_end is the destination (echo reply)
    bool passive = false;               // tail link measured passively only
    double passive_ms = kNaN;
};

class NetMap {
public:
    NetMap(WinProbe& wp, int max_ttl = 24, int probes_per_ttl = 2, double gap_ms = 3.0,
           int timeout_ms = 1000);

    // One measurement sweep over the given destinations (blocking).
    void sweep(const std::vector<std::string>& dsts,
               const std::map<std::string, RemoteStats>& passive);
    long sweeps() const { return sweeps_; }

    // Snapshot of the merged graph (thread-safe copies).
    std::vector<std::string> nodes() const;
    std::vector<EdgeRec> edges() const;
    std::map<std::string, RouteRec> routes() const;
    // primary (most-observed) route pc -> ... -> dst
    std::vector<std::string> primaryRoute(const std::string& dst) const;
    // decompose a path into measurable segments along real routes
    bool plan(const std::vector<std::string>& path, std::vector<Segment>& out) const;
    // node -> smallest TTL at which it answered (depth for the layout)
    std::map<std::string, int> depth() const;
    std::set<std::string> gateways() const;      // TTL-1 responders
    // apply capacity / traffic / W_link computed by the engine
    void setEdgeExtras(const std::map<std::pair<std::string, std::string>, EdgeRec>& extra);
    void forget(const std::set<std::string>& keep_dsts, size_t max_routes);

private:
    void rebuildEdges();
    void expand(const std::string& a, const std::string& b, std::vector<std::string>& p, int depth) const;
    std::map<std::pair<std::string, std::string>, std::vector<std::string>> redundant_;   // gap link -> chain
    WinProbe& wp_;
    int max_ttl_, q_, timeout_ms_;
    double gap_ms_;
    mutable std::mutex mtx_;
    std::map<std::string, RouteRec> routes_;
    std::map<std::pair<std::string, std::string>, EdgeRec> edges_;
    long sweeps_ = 0;
};

}  // namespace are

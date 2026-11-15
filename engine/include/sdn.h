// sdn.h - SDN integration layer: OpenFlow 1.3 flow-mod generation, sent as
// Ryu ofctl_rest JSON (POST /stats/flowentry/add|delete) to the controller.
//
// Cookie plan (lets each rule family be replaced atomically):
//   0x10        per-link telemetry flows between monitor hosts   prio 300
//   0x20        baseline Dijkstra routing for user traffic       prio 100
//   0x30/0x31   active (hot-swapped) routing, make-before-break  prio 150
//   0x40 + arm  shadow-routing ICMP probe steering               prio 200
// Shadow routing: probe rules match ip_proto=1 (ICMP) between the probe
// hosts only, so real user traffic is never moved by an experiment.
#pragma once

#include <cstdint>
#include <string>

#include "common.h"
#include "http_client.h"
#include "topology.h"

namespace are {

class SdnController {
public:
    SdnController(const HttpClient& http, Topology& topo) : http_(http), topo_(topo) {}

    // match fields: Ryu names (eth_type, ip_proto, ipv4_src, ipv4_dst)
    bool addFlow(const std::string& sw, uint64_t cookie, int priority,
                 const std::string& match_json, int out_port, bool dec_ttl);
    bool deleteCookie(uint64_t cookie);          // on every switch

    void installMonitorFlows();                  // 0x10
    // Destination-based routing towards every user host along `paths`
    // (first hop switch -> last hop switch). Used for the baseline protocol.
    void installBaselineRouting(const std::map<std::string, std::map<std::string, Path>>& tree);
    // Bidirectional rules for (a,b) along `p` (p goes a.sw -> b.sw).
    // Returns false if any flow-mod failed (the caller must roll the cookie back).
    bool installPairPath(uint64_t cookie, int priority, const Host& a, const Host& b,
                         const Path& p, bool icmp_only);

    int flowModsSent() const { return sent_; }
    int flowModsFailed() const { return failed_; }

private:
    const HttpClient& http_;
    Topology& topo_;
    int sent_ = 0, failed_ = 0;
};

}  // namespace are

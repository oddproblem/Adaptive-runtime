// topology.h - network graph built from the testbed's /topo inventory.
#pragma once

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "common.h"

namespace are {

class Topology {
public:
    // Parse the JSON returned by GET /topo.
    void load(const std::string& topo_json);
    // Live mode: replace the graph with arbitrary nodes (IP addresses, "pc")
    // and measured links. directed=true keeps only a->b adjacency (traceroute
    // edges point away from the PC). The caller must hold mtx().
    void setGraph(const std::vector<std::string>& nodes, const std::vector<LinkState>& links,
                  bool directed);

    std::vector<std::string> switches() const;
    const std::map<std::string, Host>& hosts() const { return hosts_; }
    const Host& host(const std::string& name) const { return hosts_.at(name); }
    const Host* hostByIp(const std::string& ip) const;
    const std::map<std::string, Host>& monitors() const { return monitors_; }

    // neighbours of a switch (switch graph only)
    std::vector<std::string> neighbours(const std::string& sw) const;
    // undirected link lookup
    LinkState* link(const std::string& a, const std::string& b);
    const LinkState* link(const std::string& a, const std::string& b) const;
    std::vector<LinkState*> links();
    // output port on `sw` that leads to switch `next`
    int portTowards(const std::string& sw, const std::string& next) const;
    // BFS hop distance between switches (for the A* heuristic)
    int hopDistance(const std::string& a, const std::string& b) const;

    std::mutex& mtx() { return mtx_; }

    // Thread-safe helpers for the telemetry thread's ML step. Both take mtx()
    // themselves, so the caller must NOT hold it. Rows are in links() order.
    // linkFeatureSnapshot: [delay_ms (1.0 if unmeasured), loss, 1/avail_bw] per link.
    std::vector<std::vector<double>> linkFeatureSnapshot();
    // applyLinkWeights: writes W_link per link; returns false (and writes
    // nothing) if the size does not match the current link count.
    bool applyLinkWeights(const std::vector<double>& w);

    std::string toJson() const;

private:
    static std::string key(const std::string& a, const std::string& b) {
        return a < b ? a + "|" + b : b + "|" + a;
    }
    std::set<std::string> switches_;
    std::map<std::string, LinkState> links_;          // key(a,b)
    std::map<std::string, std::vector<std::string>> adj_;
    std::map<std::string, Host> hosts_;               // user hosts h*
    std::map<std::string, Host> monitors_;            // per-switch monitor hosts m*
    mutable std::mutex mtx_;
};

}  // namespace are

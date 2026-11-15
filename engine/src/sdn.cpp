// sdn.cpp
#include "sdn.h"

#include <iostream>
#include <sstream>

#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

static int dpidOf(const std::string& sw) { return std::stoi(sw.substr(1)); }

bool SdnController::addFlow(const std::string& sw, uint64_t cookie, int priority,
                            const std::string& match_json, int out_port, bool dec_ttl) {
    json actions = json::array();
    if (dec_ttl) actions.push_back({{"type", "DEC_NW_TTL"}});
    actions.push_back({{"type", "OUTPUT"}, {"port", out_port}});
    json fm = {{"dpid", dpidOf(sw)}, {"cookie", cookie}, {"table_id", 0},
               {"priority", priority}, {"match", json::parse(match_json)},
               {"actions", actions}};
    auto r = http_.post("/stats/flowentry/add", fm.dump());
    ++sent_;
    if (!r.ok()) { ++failed_; std::cerr << "[sdn] flow-mod failed on " << sw << ": " << r.body << "\n"; }
    return r.ok();
}

bool SdnController::deleteCookie(uint64_t cookie) {
    bool ok = true;
    for (auto& sw : topo_.switches()) {
        json fm = {{"dpid", dpidOf(sw)}, {"cookie", cookie}, {"cookie_mask", -1}};
        auto r = http_.post("/stats/flowentry/delete", fm.dump());
        ++sent_;
        if (!r.ok()) { ok = false; ++failed_; }
    }
    return ok;
}

void SdnController::installMonitorFlows() {
    // For each link a-b: m_a <-> m_b traverses exactly that link.
    for (auto* l : topo_.links()) {
        auto ia = topo_.monitors().find("m" + l->a.substr(1));
        auto ib = topo_.monitors().find("m" + l->b.substr(1));
        if (ia == topo_.monitors().end() || ib == topo_.monitors().end()) continue;
        const Host& ma = ia->second; const Host& mb = ib->second;
        auto m = [](const std::string& s, const std::string& d) {
            return json({{"eth_type", 2048}, {"ipv4_src", s}, {"ipv4_dst", d}}).dump();
        };
        addFlow(l->a, 0x10, 300, m(ma.ip, mb.ip), l->port_a, false);   // a -> b
        addFlow(l->b, 0x10, 300, m(ma.ip, mb.ip), mb.sw_port, false);  // b -> m_b
        addFlow(l->b, 0x10, 300, m(mb.ip, ma.ip), l->port_b, false);   // b -> a
        addFlow(l->a, 0x10, 300, m(mb.ip, ma.ip), ma.sw_port, false);  // a -> m_a
    }
}

void SdnController::installBaselineRouting(
        const std::map<std::string, std::map<std::string, Path>>& tree) {
    // tree[dst_host][src_switch] = path src_switch -> dst_host.sw
    for (auto& [hname, from] : tree) {
        const Host& h = topo_.host(hname);
        std::string match = json({{"eth_type", 2048}, {"ipv4_dst", h.ip}}).dump();
        std::map<std::string, int> out;   // next-hop port per switch (tree)
        for (auto& [src_sw, p] : from) {
            for (size_t i = 0; i + 1 < p.size(); ++i)
                out.emplace(p[i], topo_.portTowards(p[i], p[i + 1]));
        }
        out[h.sw] = h.sw_port;
        for (auto& [sw, port] : out) addFlow(sw, 0x20, 100, match, port, true);
    }
}

bool SdnController::installPairPath(uint64_t cookie, int priority, const Host& a, const Host& b,
                                    const Path& p, bool icmp_only) {
    bool ok = true;
    auto match = [&](const std::string& s, const std::string& d) {
        json m = {{"eth_type", 2048}, {"ipv4_src", s}, {"ipv4_dst", d}};
        if (icmp_only) m["ip_proto"] = 1;
        return m.dump();
    };
    // forward a -> b
    for (size_t i = 0; i < p.size(); ++i) {
        int port = (i + 1 < p.size()) ? topo_.portTowards(p[i], p[i + 1]) : b.sw_port;
        ok = addFlow(p[i], cookie, priority, match(a.ip, b.ip), port, true) && ok;
    }
    // reverse b -> a
    for (size_t i = p.size(); i-- > 0;) {
        int port = (i > 0) ? topo_.portTowards(p[i], p[i - 1]) : a.sw_port;
        ok = addFlow(p[i], cookie, priority, match(b.ip, a.ip), port, true) && ok;
    }
    return ok;
}

}  // namespace are

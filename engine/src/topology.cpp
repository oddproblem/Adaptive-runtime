// topology.cpp
#include "topology.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <sstream>
#include <stdexcept>

#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

const char* algoName(Algo a) {
    switch (a) {
        case Algo::Dijkstra: return "Dijkstra";
        case Algo::AStar:    return "A*";
        case Algo::ACO:      return "ACO";
        case Algo::GA:       return "GA";
    }
    return "?";
}

std::string pathStr(const Path& p) {
    std::string s;
    for (size_t i = 0; i < p.size(); ++i) {
        if (i) s += "-";
        s += p[i];
    }
    return s;
}

void Topology::load(const std::string& topo_json) {
    json j = json::parse(topo_json);
    std::lock_guard<std::mutex> lk(mtx_);
    switches_.clear(); links_.clear(); adj_.clear(); hosts_.clear(); monitors_.clear();

    for (auto& n : j.at("nodes"))
        if (n.get<std::string>()[0] == 's') switches_.insert(n.get<std::string>());

    for (auto& h : j.at("hosts").items()) {
        Host host;
        host.name = h.key();
        host.ip = h.value().at("ip").get<std::string>();
        host.mac = h.value().at("mac").get<std::string>();
        host.sw = h.value().at("switch").get<std::string>();
        host.pid = h.value().value("pid", -1);
        (host.name[0] == 'm' ? monitors_ : hosts_)[host.name] = host;
    }

    for (auto& l : j.at("links")) {
        std::string a = l.at("a"), b = l.at("b");
        int pa = l.at("port_a").is_null() ? -1 : l.at("port_a").get<int>();
        int pb = l.at("port_b").is_null() ? -1 : l.at("port_b").get<int>();
        bool sa = switches_.count(a) > 0, sb = switches_.count(b) > 0;
        if (sa && sb) {
            LinkState ls;
            ls.a = a; ls.b = b; ls.port_a = pa; ls.port_b = pb;
            ls.capacity_mbps = l.at("cfg").value("bw", 1000.0);
            links_[key(a, b)] = ls;
            adj_[a].push_back(b);
            adj_[b].push_back(a);
        } else {
            // host <-> switch attachment: record the switch-side port
            const std::string& hname = sa ? b : a;
            int swport = sa ? pa : pb;
            auto it = hosts_.find(hname);
            if (it != hosts_.end()) it->second.sw_port = swport;
            auto im = monitors_.find(hname);
            if (im != monitors_.end()) im->second.sw_port = swport;
        }
    }
    if (switches_.empty()) throw std::runtime_error("topology has no switches");
}

void Topology::setGraph(const std::vector<std::string>& nodes, const std::vector<LinkState>& links,
                        bool directed) {
    switches_.clear(); links_.clear(); adj_.clear();
    for (auto& n : nodes) switches_.insert(n);
    for (auto& l : links) {
        bool fresh = links_.find(key(l.a, l.b)) == links_.end();
        links_[key(l.a, l.b)] = l;
        auto& out = adj_[l.a];
        if (std::find(out.begin(), out.end(), l.b) == out.end()) out.push_back(l.b);
        if (!directed && fresh) adj_[l.b].push_back(l.a);
    }
}

std::vector<std::string> Topology::switches() const {
    return {switches_.begin(), switches_.end()};
}

const Host* Topology::hostByIp(const std::string& ip) const {
    for (auto& [n, h] : hosts_) if (h.ip == ip) return &h;
    return nullptr;
}

std::vector<std::string> Topology::neighbours(const std::string& sw) const {
    auto it = adj_.find(sw);
    return it == adj_.end() ? std::vector<std::string>{} : it->second;
}

LinkState* Topology::link(const std::string& a, const std::string& b) {
    auto it = links_.find(key(a, b));
    return it == links_.end() ? nullptr : &it->second;
}
const LinkState* Topology::link(const std::string& a, const std::string& b) const {
    auto it = links_.find(key(a, b));
    return it == links_.end() ? nullptr : &it->second;
}

std::vector<LinkState*> Topology::links() {
    std::vector<LinkState*> v;
    for (auto& [k, l] : links_) v.push_back(&l);
    return v;
}

int Topology::portTowards(const std::string& sw, const std::string& next) const {
    const LinkState* l = link(sw, next);
    if (!l) return -1;
    return l->a == sw ? l->port_a : l->port_b;
}

int Topology::hopDistance(const std::string& a, const std::string& b) const {
    if (a == b) return 0;
    std::map<std::string, int> d{{a, 0}};
    std::deque<std::string> q{a};
    while (!q.empty()) {
        auto u = q.front(); q.pop_front();
        for (auto& v : neighbours(u)) {
            if (d.count(v)) continue;
            d[v] = d[u] + 1;
            if (v == b) return d[v];
            q.push_back(v);
        }
    }
    return 1 << 20;
}

std::string Topology::toJson() const {
    json j;
    j["switches"] = std::vector<std::string>(switches_.begin(), switches_.end());
    for (auto& [k, l] : links_) {
        j["links"].push_back({
            {"a", l.a}, {"b", l.b}, {"capacity_mbps", l.capacity_mbps},
            {"delay_ms", std::isfinite(l.delay_ms) ? json(l.delay_ms) : json(nullptr)},
            {"jitter_ms", l.jitter_ms}, {"loss", l.loss}, {"util", l.util},
            {"avail_bw_mbps", l.availBwMbps()},
            {"w_link", std::isfinite(l.w_link) ? json(l.w_link) : json(nullptr)},
            {"samples", l.samples}});
    }
    for (auto& [n, h] : hosts_)
        j["hosts"][n] = {{"ip", h.ip}, {"switch", h.sw}, {"port", h.sw_port}};
    return j.dump();
}

std::vector<std::vector<double>> Topology::linkFeatureSnapshot() {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<std::vector<double>> rows;
    rows.reserve(links_.size());
    for (auto& [k, l] : links_)
        rows.push_back({std::isfinite(l.delay_ms) ? l.delay_ms : 1.0, l.loss,
                        1.0 / std::max(l.availBwMbps(), 0.1)});
    return rows;
}

bool Topology::applyLinkWeights(const std::vector<double>& w) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (w.size() != links_.size()) return false;
    size_t i = 0;
    for (auto& [k, l] : links_) l.w_link = w[i++];
    return true;
}

}  // namespace are

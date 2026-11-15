// netmap.cpp
#include "netmap.h"

#include <arpa/inet.h>

#include <algorithm>
#include <cmath>
#include <functional>

namespace are {

namespace {

const std::string kPc = "pc";

std::string canon(const std::string& ip) {
    if (ip.find(':') != std::string::npos) {
        in6_addr a{};
        char buf[INET6_ADDRSTRLEN];
        if (inet_pton(AF_INET6, ip.c_str(), &a) == 1 && inet_ntop(AF_INET6, &a, buf, sizeof(buf)))
            return buf;
        return ip;
    }
    in_addr a{};
    char buf[INET_ADDRSTRLEN];
    if (inet_pton(AF_INET, ip.c_str(), &a) == 1 && inet_ntop(AF_INET, &a, buf, sizeof(buf))) return buf;
    return ip;
}

double ema(double old, double x, double a) { return std::isfinite(old) ? a * x + (1 - a) * old : x; }

}  // namespace

std::vector<int> RouteRec::positions() const {
    std::vector<int> p;
    for (auto& [ttl, resp] : hops) {
        if (dest_ttl > 0 && ttl > dest_ttl) break;
        if (!resp.empty()) p.push_back(ttl);
    }
    return p;
}

std::vector<std::string> RouteRec::responders(int ttl) const {
    std::vector<std::string> out;
    auto it = hops.find(ttl);
    if (it == hops.end()) return out;
    long total = 0;
    for (auto& [ip, h] : it->second) total += h.replies;
    for (auto& [ip, h] : it->second)
        if (total == 0 || h.replies * 10 >= total) out.push_back(ip);
    return out;
}

std::string RouteRec::primary(int ttl) const {
    auto it = hops.find(ttl);
    if (it == hops.end()) return "";
    std::string best;
    long n = -1;
    for (auto& [ip, h] : it->second) if (h.replies > n) { n = h.replies; best = ip; }
    return best;
}

NetMap::NetMap(WinProbe& wp, int max_ttl, int q, double gap_ms, int timeout_ms)
    : wp_(wp), max_ttl_(max_ttl), q_(q), timeout_ms_(timeout_ms), gap_ms_(gap_ms) {}

void NetMap::sweep(const std::vector<std::string>& dsts_in,
                   const std::map<std::string, RemoteStats>& passive) {
    struct Meta { std::string dst; int ttl; };
    std::vector<ProbeSpec> specs;
    std::vector<Meta> meta;
    std::vector<std::string> dsts;
    for (auto& d : dsts_in) dsts.push_back(canon(d));
    {
        std::lock_guard<std::mutex> lk(mtx_);
        double at = 0;
        for (auto& d : dsts) {
            RouteRec& r = routes_[d];
            if (r.dst.empty()) { r.dst = d; r.family = d.find(':') != std::string::npos ? 6 : 4; }
            int limit = r.reached() ? std::min(max_ttl_, r.dest_ttl + 1)
                                    : std::min(max_ttl_, std::max(16, r.last_resp_ttl + 3));
            for (int ttl = 1; ttl <= limit; ++ttl) {
                int n = (r.reached() && ttl >= r.dest_ttl) ? q_ + 1 : q_;
                for (int k = 0; k < n; ++k) {
                    specs.push_back({d, ttl, timeout_ms_, at});
                    meta.push_back({d, ttl});
                    at += gap_ms_;
                }
            }
        }
    }
    auto replies = wp_.batch(specs);
    double t = now_s();

    std::lock_guard<std::mutex> lk(mtx_);
    ++sweeps_;
    // per destination: ttl -> (sent, answered, responder -> min rtt), echo ttl
    struct TtlObs { int sent = 0, ans = 0; std::map<std::string, double> rtt; bool ttl_exceeded = false; };
    std::map<std::string, std::map<int, TtlObs>> obs;
    std::map<std::string, int> echo_ttl;
    for (size_t i = 0; i < replies.size() && i < meta.size(); ++i) {
        auto& m = meta[i];
        auto& o = obs[m.dst][m.ttl];
        ++o.sent;
        const ProbeReply& rp = replies[i];
        if (!rp.ok() || !std::isfinite(rp.rtt_ms)) continue;
        std::string from = canon(rp.from);
        if (rp.kind == ProbeReply::Echo) {
            if (from != m.dst) continue;
            auto it = echo_ttl.find(m.dst);
            if (it == echo_ttl.end() || m.ttl < it->second) echo_ttl[m.dst] = m.ttl;
        } else {
            o.ttl_exceeded = true;
        }
        ++o.ans;
        auto it = o.rtt.find(from);
        if (it == o.rtt.end() || rp.rtt_ms < it->second) o.rtt[from] = rp.rtt_ms;
    }

    for (auto& [d, per_ttl] : obs) {
        RouteRec& r = routes_[d];
        ++r.sweeps;
        r.last_probe_t = t;
        auto e = echo_ttl.find(d);
        if (e != echo_ttl.end()) { r.dest_ttl = e->second; r.dest_miss = 0; }
        else if (r.reached()) {
            auto o = per_ttl.find(r.dest_ttl + 1);
            if (o != per_ttl.end() && o->second.ttl_exceeded) { r.dest_ttl = -1; r.dest_miss = 0; }  // route got longer
            // Otherwise the cached dest_ttl is only trusted while the destination keeps
            // answering: after 3 sweeps without any echo reply (path change beyond the
            // probed range, host now ignores ping) forget it and re-explore the full range.
            else if (++r.dest_miss >= 3) { r.dest_ttl = -1; r.dest_miss = 0; }
        }
        for (auto& [ttl, o] : per_ttl) {
            if (r.reached() && ttl > r.dest_ttl) continue;
            r.succ_ema[ttl] = ema(r.succ_ema.count(ttl) ? r.succ_ema[ttl] : kNaN,
                                  o.sent ? static_cast<double>(o.ans) / o.sent : 0.0, 0.3);
            for (auto& [ip, rtt] : o.rtt) {
                if (ip == d && r.reached() && ttl != r.dest_ttl) continue;
                HopRec& h = r.hops[ttl][ip];
                h.replies += 1;
                h.rtt_ema = ema(h.rtt_ema, rtt, 0.3);
                h.rtt_min = std::isfinite(h.rtt_min) ? std::min(h.rtt_min, rtt) : rtt;
                h.last_rtt = rtt;
                h.last_sweep = sweeps_;
                if (!r.reached() || ttl <= r.dest_ttl) r.last_resp_ttl = std::max(r.last_resp_ttl, ttl);
            }
        }
        // drop routers not seen for a long time (route changes) and stale hops past the destination
        for (auto it = r.hops.begin(); it != r.hops.end();) {
            for (auto h = it->second.begin(); h != it->second.end();)
                h = (sweeps_ - h->second.last_sweep > 40) ? it->second.erase(h) : std::next(h);
            bool past = r.reached() && it->first > r.dest_ttl;
            it = (it->second.empty() || past) ? r.hops.erase(it) : std::next(it);
        }
        r.last_resp_ttl = r.hops.empty() ? 0 : r.hops.rbegin()->first;
    }

    rebuildEdges();

    // ---- per-sweep link samples
    std::map<std::pair<std::string, std::string>, std::vector<double>> c_samples, l_samples;
    for (auto& [d, per_ttl] : obs) {
        RouteRec& r = routes_[d];
        auto pos = r.positions();
        if (pos.empty()) continue;
        // persistent loss along the route (rate-limited routers do not count)
        std::map<int, double> s, L;
        for (int k : pos) {
            auto o = per_ttl.find(k);
            s[k] = (o != per_ttl.end() && o->second.sent) ? static_cast<double>(o->second.ans) / o->second.sent : kNaN;
        }
        double run = 0.0;
        bool any = false;
        for (auto it = pos.rbegin(); it != pos.rend(); ++it) {
            if (std::isfinite(s[*it])) { run = any ? std::max(run, s[*it]) : s[*it]; any = true; }
            L[*it] = any ? 1.0 - run : kNaN;
        }
        // Routers answer TTL probes from their slow control plane, which adds
        // delay that real traffic never sees. A router cannot be farther away
        // than any router after it, so its forwarding RTT is estimated as
        // min(own RTT, every later hop's RTT) on this route in this sweep.
        std::map<int, double> down_min;      // min RTT at positions >= k (this sweep)
        {
            double m = kInf;
            for (auto it = pos.rbegin(); it != pos.rend(); ++it) {
                auto ht = r.hops.find(*it);
                if (ht != r.hops.end())
                    for (auto& [ip, h] : ht->second)
                        if (h.last_sweep == sweeps_ && std::isfinite(h.last_rtt)) m = std::min(m, h.last_rtt);
                down_min[*it] = m;
            }
        }
        auto rttAt = [&](int ttl, const std::string& ip) -> double {
            if (ttl == 0) return 0.0;
            auto ht = r.hops.find(ttl);
            if (ht == r.hops.end()) return kNaN;
            auto h = ht->second.find(ip);
            if (h == ht->second.end() || h->second.last_sweep != sweeps_) return kNaN;
            auto nx = std::upper_bound(pos.begin(), pos.end(), ttl);
            double later = nx == pos.end() ? kInf : down_min[*nx];
            return std::min(h->second.last_rtt, later);
        };
        int prev = 0;
        for (int k : pos) {
            std::vector<std::string> us = prev == 0 ? std::vector<std::string>{kPc} : r.responders(prev);
            for (auto& u : us)
                for (auto& v : r.responders(k)) {
                    auto key = std::make_pair(u, v);
                    double a = rttAt(prev, u), b = rttAt(k, v);
                    if (std::isfinite(a) && std::isfinite(b)) c_samples[key].push_back(b - a);
                    double La = prev == 0 ? 0.0 : L[prev], Lb = L[k];
                    if (std::isfinite(La) && std::isfinite(Lb) && La < 0.999)
                        l_samples[key].push_back(std::clamp((Lb - La) / (1.0 - La), 0.0, 1.0));
                }
            prev = k;
        }
        // tail link to a destination that ignores echo: passive RTT from tshark
        if (!r.reached() && r.last_resp_ttl > 0) {
            auto ps = passive.find(d);
            double prtt = -1;
            if (ps != passive.end())
                prtt = ps->second.initial_rtt_ms > 0 ? ps->second.initial_rtt_ms : ps->second.ack_rtt_min_ms;
            if (prtt > 0)
                for (auto& u : r.responders(r.last_resp_ttl)) {
                    double a = rttAt(r.last_resp_ttl, u);
                    if (!std::isfinite(a)) {
                        auto ht = r.hops[r.last_resp_ttl].find(u);
                        if (ht != r.hops[r.last_resp_ttl].end()) a = ht->second.rtt_min;
                    }
                    if (std::isfinite(a)) c_samples[{u, d}].push_back(std::max(0.0, prtt - a));
                }
        }
    }
    for (auto& [key, v] : c_samples) {
        auto it = edges_.find(key);
        if (it == edges_.end() || v.empty()) continue;
        EdgeRec& e = it->second;
        double c = 0;
        for (double x : v) c += x;
        c /= v.size();
        double prev = e.contrib_ema;
        e.contrib_ema = ema(e.contrib_ema, c, 0.3);
        e.jitter_ms = std::isfinite(prev) ? ema(e.jitter_ms, std::fabs(c - prev) / 2.0, 0.3) : 0.0;
        e.delay_ms = std::max(0.0, e.contrib_ema) / 2.0;
        e.estimated = false;
        ++e.samples;
        // start-up cost for the static Dijkstra protocol: mean of the first 3 samples, then frozen
        if (e.samples <= 3) {
            double d1 = std::max(0.0, c) / 2.0;
            e.base_delay_ms = e.samples == 1 ? d1 : (e.base_delay_ms * (e.samples - 1) + d1) / e.samples;
        }
        e.last_update = t;
    }
    for (auto& [key, v] : l_samples) {
        auto it = edges_.find(key);
        if (it == edges_.end() || v.empty()) continue;
        double l = 0;
        for (double x : v) l += x;
        it->second.loss = ema(it->second.samples > 1 ? it->second.loss : kNaN, l / v.size(), 0.2);
    }
    // Links whose two routers never answered in the same sweep (heavy ICMP
    // rate-limiting): estimate from each router's lowest RTT over all sweeps.
    for (auto& [d, r] : routes_) {
        auto pos = r.positions();
        int prev = 0;
        for (int k : pos) {
            std::vector<std::string> us = prev == 0 ? std::vector<std::string>{kPc} : r.responders(prev);
            for (auto& u : us)
                for (auto& v : r.responders(k)) {
                    auto it = edges_.find({u, v});
                    if (it == edges_.end() || it->second.samples > 0) continue;
                    double a = prev == 0 ? 0.0 : r.hops[prev][u].rtt_min, b = r.hops[k][v].rtt_min;
                    if (!std::isfinite(a) || !std::isfinite(b)) continue;
                    EdgeRec& e = it->second;
                    e.contrib_ema = b - a;
                    e.delay_ms = std::max(0.0, b - a) / 2.0;
                    e.base_delay_ms = e.delay_ms;
                    e.estimated = true;
                }
            prev = k;
        }
    }
}

void NetMap::rebuildEdges() {
    // caller holds mtx_
    std::map<std::pair<std::string, std::string>, EdgeRec> fresh;
    for (auto& [d, r] : routes_) {
        auto pos = r.positions();
        int prev = 0;
        for (int k : pos) {
            std::vector<std::string> us = prev == 0 ? std::vector<std::string>{kPc} : r.responders(prev);
            for (auto& u : us)
                for (auto& v : r.responders(k)) {
                    if (u == v) continue;
                    auto key = std::make_pair(u, v);
                    EdgeRec& e = fresh[key];
                    if (e.u.empty()) {
                        auto old = edges_.find(key);
                        if (old != edges_.end()) { e = old->second; e.route_ttl.clear(); }
                        e.u = u; e.v = v; e.span = k - prev; e.tail = false;
                    }
                    e.span = std::min(e.span, k - prev);
                    e.route_ttl[d] = {prev, k};
                }
            prev = k;
        }
        if (!r.reached() && r.last_resp_ttl > 0)
            for (auto& u : r.responders(r.last_resp_ttl)) {
                if (u == d) continue;
                auto key = std::make_pair(u, d);
                EdgeRec& e = fresh[key];
                if (e.u.empty()) {
                    auto old = edges_.find(key);
                    if (old != edges_.end()) e = old->second;
                    e.u = u; e.v = d; e.tail = true; e.span = 1;
                    e.route_ttl.clear();
                }
            }
    }
    // Gap links: u -> v spanning k hops because the routers in between did not
    // answer on that route. If the graph already holds a chain u -> ... -> v of
    // exactly k hops (seen on other routes), the gap link is that chain, not a
    // second path: drop it and let its routes run along the chain.
    redundant_.clear();
    std::map<std::string, std::vector<std::string>> out;
    for (auto& [k, e] : fresh) if (!e.tail) out[e.u].push_back(e.v);
    std::vector<std::pair<int, std::pair<std::string, std::string>>> gaps;
    for (auto& [k, e] : fresh) if (!e.tail && e.span > 1) gaps.push_back({e.span, k});
    std::sort(gaps.rbegin(), gaps.rend());
    for (auto& [span, key] : gaps) {
        auto it = fresh.find(key);
        if (it == fresh.end()) continue;
        std::vector<std::string> path{key.first};
        std::set<std::string> seen{key.first};
        std::function<bool(const std::string&, int)> dfs = [&](const std::string& u, int acc) -> bool {
            if (u == key.second) return acc == span;
            if (acc >= span) return false;
            for (auto& v : out[u]) {
                if (u == key.first && v == key.second) continue;     // the gap link itself
                if (seen.count(v)) continue;
                auto e = fresh.find({u, v});
                if (e == fresh.end()) continue;
                seen.insert(v); path.push_back(v);
                if (dfs(v, acc + e->second.span)) return true;
                seen.erase(v); path.pop_back();
            }
            return false;
        };
        if (!dfs(key.first, 0)) continue;
        for (auto& [R, kk] : it->second.route_ttl) {
            int s = kk.first;
            for (size_t i = 0; i + 1 < path.size(); ++i) {
                EdgeRec& eb = fresh[{path[i], path[i + 1]}];
                if (!eb.route_ttl.count(R)) eb.route_ttl[R] = {s, s + eb.span};
                s += eb.span;
            }
        }
        redundant_[key] = path;
        auto& o = out[key.first];
        o.erase(std::remove(o.begin(), o.end(), key.second), o.end());
        fresh.erase(it);
    }
    edges_.swap(fresh);
}

void NetMap::expand(const std::string& a, const std::string& b, std::vector<std::string>& p,
                    int depth) const {
    auto r = redundant_.find({a, b});
    if (edges_.count({a, b}) || r == redundant_.end() || depth > 8) { p.push_back(b); return; }
    for (size_t i = 0; i + 1 < r->second.size(); ++i) expand(r->second[i], r->second[i + 1], p, depth + 1);
}

std::vector<std::string> NetMap::nodes() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::set<std::string> n{kPc};
    for (auto& [k, e] : edges_) { n.insert(e.u); n.insert(e.v); }
    return {n.begin(), n.end()};
}

std::vector<EdgeRec> NetMap::edges() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::vector<EdgeRec> v;
    for (auto& [k, e] : edges_) v.push_back(e);
    return v;
}

std::map<std::string, RouteRec> NetMap::routes() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return routes_;
}

std::vector<std::string> NetMap::primaryRoute(const std::string& dst) const {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = routes_.find(canon(dst));
    if (it == routes_.end()) return {};
    const RouteRec& r = it->second;
    std::vector<std::string> hops{kPc};
    for (int k : r.positions()) {
        std::string n = r.primary(k);
        if (!n.empty() && n != hops.back()) hops.push_back(n);
    }
    if (!r.reached() && hops.back() != r.dst && edges_.count({hops.back(), r.dst})) hops.push_back(r.dst);
    std::vector<std::string> p{kPc};                 // gap links resolved into their chains
    for (size_t i = 0; i + 1 < hops.size(); ++i) expand(hops[i], hops[i + 1], p, 0);
    return p;
}

bool NetMap::plan(const std::vector<std::string>& path, std::vector<Segment>& out) const {
    std::lock_guard<std::mutex> lk(mtx_);
    out.clear();
    size_t n = path.size();
    if (n < 2) return false;
    size_t i = 0;
    while (i + 1 < n) {
        auto e0 = edges_.find({path[i], path[i + 1]});
        if (e0 == edges_.end()) return false;
        if (e0->second.tail) {
            Segment s;
            s.passive = true;
            s.node_start = path[i]; s.node_end = path[i + 1];
            s.passive_ms = e0->second.contrib_ema;
            out.push_back(s);
            ++i;
            continue;
        }
        // a segment may only start / end at a node that answered on route R at
        // that TTL (links filled in from other routes are pass-through only)
        auto observed = [&](const std::string& R, const std::string& node, int ttl) {
            if (node == kPc) return ttl == 0;
            const RouteRec& rr = routes_.at(R);
            auto ht = rr.hops.find(ttl);
            return ht != rr.hops.end() && ht->second.count(node) > 0;
        };
        std::string bestR;
        size_t bestJ = i;
        int bestStart = 0, bestEnd = 0;
        for (auto& [R, kk] : e0->second.route_ttl) {
            int start = kk.first, end = kk.second;
            if (!observed(R, path[i], start)) continue;
            size_t j = i + 1, lastJ = i;
            int lastEnd = 0;
            if (observed(R, path[j], end)) { lastJ = j; lastEnd = end; }
            while (j + 1 < n) {
                auto e = edges_.find({path[j], path[j + 1]});
                if (e == edges_.end() || e->second.tail) break;
                auto rt = e->second.route_ttl.find(R);
                if (rt == e->second.route_ttl.end() || rt->second.first != end) break;
                end = rt->second.second;
                ++j;
                if (observed(R, path[j], end)) { lastJ = j; lastEnd = end; }
            }
            if (lastJ > bestJ) { bestJ = lastJ; bestR = R; bestStart = start; bestEnd = lastEnd; }
        }
        if (bestR.empty()) return false;
        const RouteRec& r = routes_.at(bestR);
        Segment s;
        s.route_dst = bestR;
        s.ttl_start = path[i] == kPc ? 0 : bestStart;
        s.ttl_end = bestEnd;
        s.node_start = path[i];
        s.node_end = path[bestJ];
        s.end_echo = (path[bestJ] == bestR && r.reached() && bestEnd == r.dest_ttl);
        out.push_back(s);
        i = bestJ;
    }
    return true;
}

std::map<std::string, int> NetMap::depth() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::map<std::string, int> d{{kPc, 0}};
    for (auto& [dst, r] : routes_)
        for (auto& [ttl, resp] : r.hops)
            for (auto& [ip, h] : resp) {
                auto it = d.find(ip);
                if (it == d.end() || ttl < it->second) d[ip] = ttl;
            }
    for (auto& [k, e] : edges_)
        if (e.tail && !d.count(e.v) && d.count(e.u)) d[e.v] = d[e.u] + e.span;
    return d;
}

std::set<std::string> NetMap::gateways() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::set<std::string> g;
    for (auto& [dst, r] : routes_)
        for (auto& ip : r.responders(1)) g.insert(ip);
    return g;
}

void NetMap::setEdgeExtras(const std::map<std::pair<std::string, std::string>, EdgeRec>& extra) {
    std::lock_guard<std::mutex> lk(mtx_);
    for (auto& [k, x] : extra) {
        auto it = edges_.find(k);
        if (it == edges_.end()) continue;
        it->second.capacity_mbps = x.capacity_mbps;
        it->second.traffic_mbps = x.traffic_mbps;
        it->second.util = x.util;
        it->second.w_link = x.w_link;
    }
}

void NetMap::forget(const std::set<std::string>& keep, size_t max_routes) {
    std::lock_guard<std::mutex> lk(mtx_);
    if (routes_.size() <= max_routes) return;
    std::vector<std::pair<double, std::string>> idle;
    for (auto& [d, r] : routes_) if (!keep.count(d)) idle.push_back({r.last_probe_t, d});
    std::sort(idle.begin(), idle.end());
    for (auto& [t, d] : idle) {
        if (routes_.size() <= max_routes) break;
        routes_.erase(d);
    }
    rebuildEdges();
}

}  // namespace are

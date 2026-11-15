// live_engine.cpp
#include "live_engine.h"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>

#include "anova.h"
#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

namespace {

const std::string kPc = "pc";

double wallNow() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}
json num(double x) { return std::isfinite(x) ? json(x) : json(nullptr); }

std::string shell(const std::string& cmd) {
    std::string out;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return out;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) out += buf;
    pclose(f);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

}  // namespace

// ---------------------------------------------------------------- config ---
LiveConfig LiveConfig::load(const std::string& path) {
    LiveConfig c;
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open config " + path);
    json j = json::parse(f);
    auto s = [&](const char* k, std::string& v) { if (j.contains(k)) v = j[k].get<std::string>(); };
    auto d = [&](const json& o, const char* k, double& v) { if (o.contains(k)) v = o[k].get<double>(); };
    auto i = [&](const json& o, const char* k, int& v) { if (o.contains(k)) v = o[k].get<int>(); };
    s("model", c.model); s("scaler", c.scaler); s("normalization", c.normalization);
    s("results_dir", c.results_dir); s("fifo", c.fifo); s("python", c.python);
    s("winprobe", c.winprobe); s("iface", c.iface);
    if (j.contains("anchors")) c.anchors = j["anchors"].get<std::vector<std::string>>();
    d(j, "duration_s", c.duration_s); d(j, "sweep_period_s", c.sweep_period_s);
    i(j, "warmup_sweeps", c.warmup_sweeps); i(j, "max_destinations", c.max_destinations);
    d(j, "min_bytes60", c.min_bytes60); d(j, "access_mbps", c.access_mbps);
    if (j.contains("max_routes")) c.max_routes = j["max_routes"].get<size_t>();
    d(j, "tournament_period_s", c.tournament_period_s); d(j, "trigger_cooldown_s", c.trigger_cooldown_s);
    i(j, "max_ttl", c.max_ttl); i(j, "probes_per_ttl", c.probes_per_ttl);
    i(j, "probe_timeout_ms", c.probe_timeout_ms); d(j, "probe_gap_ms", c.probe_gap_ms);
    if (j.contains("cost_weights")) { auto& o = j["cost_weights"];
        d(o, "Wd", c.cost.Wd); d(o, "Wl", c.cost.Wl); d(o, "Wb", c.cost.Wb); d(o, "Wh", c.cost.Wh); }
    if (j.contains("goodness_weights")) { auto& o = j["goodness_weights"];
        d(o, "W_hops", c.goodness.W_hops); d(o, "W_bw", c.goodness.W_bw);
        d(o, "W_latency", c.goodness.W_latency); d(o, "W_tp", c.goodness.W_tp); }
    if (j.contains("decision")) { auto& o = j["decision"];
        d(o, "w_eta", c.decision.w_eta); d(o, "w_ci", c.decision.w_ci); d(o, "w_g", c.decision.w_g);
        d(o, "ci_scale", c.decision.ci_scale); d(o, "g_scale", c.decision.g_scale);
        d(o, "threshold", c.decision.threshold); d(o, "alpha", c.decision.alpha);
        d(o, "dwell_s", c.decision.dwell_s);
        d(o, "loss_budget", c.decision.loss_budget); d(o, "rtt_budget_ms", c.decision.rtt_budget_ms); }
    if (j.contains("probe")) { auto& o = j["probe"];
        i(o, "frames", c.probe.frames); i(o, "blocks", c.probe.blocks); i(o, "pings", c.probe.pings);
        i(o, "ping_interval_ms", c.probe.ping_interval_ms); i(o, "block_tail_ms", c.probe.block_tail_ms); }
    return c;
}

// ---------------------------------------------------------------- engine ---
LiveEngine::LiveEngine(LiveConfig cfg) : cfg_(std::move(cfg)) {}

void LiveEngine::log(const std::string& s) {
    std::ostringstream os;
    os << "[" << std::fixed << std::setprecision(1) << std::setw(6) << (now_s() - t_start_) << "s] " << s;
    std::lock_guard<std::mutex> lk(log_mtx_);
    std::cout << os.str() << std::endl;
    if (log_) log_ << os.str() << std::endl;
}

void LiveEngine::writeMeta(bool live) {
    json m = {{"scenario", "live"}, {"mode", "live"}, {"live", live}, {"runner_pid", getpid()},
              {"engine_start", wall_start_}, {"iface", cfg_.iface}, {"local_ips", cfg_.local_ips},
              {"duration", cfg_.duration_s}, {"access_mbps", cfg_.access_mbps}};
    const std::string path = cfg_.results_dir + "/meta.json";
    {
        std::ofstream f(path + ".tmp");
        f << m.dump(2);
    }
    std::rename((path + ".tmp").c_str(), path.c_str());   // readers never see a half-written file
}

std::string LiveEngine::nameOf(const std::string& ip, const std::map<std::string, RemoteStats>& snap) const {
    auto it = snap.find(ip);
    if (it != snap.end()) {
        if (!it->second.sni.empty()) return it->second.sni;
        if (!it->second.dns_name.empty()) return it->second.dns_name;
    }
    auto r = rdns_.find(ip);
    return r != rdns_.end() ? r->second : "";
}

std::vector<std::string> LiveEngine::chooseTargets(const std::map<std::string, RemoteStats>& snap) {
    long now_sec = static_cast<long>(std::time(nullptr));
    std::set<std::string> prev;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        prev.insert(tracked_.begin(), tracked_.end());
    }
    std::vector<std::pair<double, std::string>> cand;
    for (auto& [ip, r] : snap) {
        if (r.icmp_only) continue;
        double b = r.bytes60(now_sec);
        if (b < cfg_.min_bytes60 && !(prev.count(ip) && b > cfg_.min_bytes60 / 4)) continue;
        cand.push_back({b * (prev.count(ip) ? 1.5 : 1.0), ip});      // hysteresis
    }
    std::sort(cand.rbegin(), cand.rend());
    std::vector<std::string> out;
    for (auto& [b, ip] : cand) {
        if (static_cast<int>(out.size()) >= cfg_.max_destinations) break;
        out.push_back(ip);
    }
    bool have_v6 = false;
    for (auto& l : cfg_.local_ips) if (l.find(':') != std::string::npos) have_v6 = true;
    for (auto& a : cfg_.anchors) {
        if (a.find(':') != std::string::npos && !have_v6) continue;
        if (std::find(out.begin(), out.end(), a) == out.end()) out.push_back(a);
    }
    std::lock_guard<std::mutex> lk(state_mtx_);
    for (auto& ip : out) {
        auto& ds = dest_[ip];
        if (!ds.dl) ds.dl = std::make_unique<DecisionLayer>(cfg_.decision);
        if (ds.tracked_since < 0) ds.tracked_since = now_s() - t_start_;
    }
    tracked_ = out;
    return out;
}

void LiveEngine::exportGraph(const std::map<std::string, RemoteStats>& snap) {
    auto edges = map_->edges();
    auto nodes = map_->nodes();
    CaptureTotals tot = cap_->totals();
    double wifi = 100;
    std::vector<std::string> tracked;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        try {
            json w = json::parse(wlan_);
            if (w.contains("rx_mbps") && w["rx_mbps"].is_number()) wifi = w["rx_mbps"].get<double>();
        } catch (...) {}
        tracked = tracked_;
    }
    double access = std::max(cfg_.access_mbps, tot.peak_mbps);
    std::map<std::pair<std::string, std::string>, double> traffic;
    for (auto& d : tracked) {
        auto it = snap.find(d);
        if (it == snap.end()) continue;
        double r = it->second.rate_in_mbps + it->second.rate_out_mbps;
        auto route = map_->primaryRoute(d);
        for (size_t i = 1; i + 1 < route.size(); ++i) traffic[{route[i], route[i + 1]}] += r;
    }
    std::vector<LinkState> links;
    std::vector<std::vector<double>> rows;
    std::set<std::string> used{kPc};
    std::map<std::pair<std::string, std::string>, EdgeRec> extras;
    for (auto& e : edges) {
        if (!e.tail && e.samples == 0 && !std::isfinite(e.delay_ms)) continue;
        LinkState l;
        l.a = e.u; l.b = e.v; l.span = e.span;
        l.capacity_mbps = e.u == kPc ? wifi : access;
        double tr = e.u == kPc ? (e.v.find(':') != std::string::npos ? tot.rate_v6_mbps : tot.rate_v4_mbps)
                               : traffic[{e.u, e.v}];
        l.delay_ms = std::isfinite(e.delay_ms) ? e.delay_ms : 0.0;     // unmeasured tail: 0, flagged
        l.jitter_ms = e.jitter_ms;
        l.loss = std::isfinite(e.loss) ? e.loss : 0.0;
        l.util = std::clamp(tr / std::max(l.capacity_mbps, 1e-3), 0.0, 0.99);
        l.samples = e.samples;
        l.base_delay_ms = std::isfinite(e.base_delay_ms) ? e.base_delay_ms : l.delay_ms;
        rows.push_back({l.delay_ms, l.loss, 1.0 / std::max(l.availBwMbps(), 0.1)});
        links.push_back(l);
        used.insert(e.u); used.insert(e.v);
        EdgeRec x;
        x.capacity_mbps = l.capacity_mbps; x.traffic_mbps = tr; x.util = l.util;
        extras[{e.u, e.v}] = x;
    }
    if (!rows.empty()) {
        auto w = model_->predict(rows);
        for (size_t i = 0; i < links.size(); ++i) {
            links[i].w_link = w[i];
            extras[{links[i].a, links[i].b}].w_link = w[i];
        }
    }
    map_->setEdgeExtras(extras);
    std::vector<std::string> nl(used.begin(), used.end());
    (void)nodes;
    std::lock_guard<std::mutex> lk(topo_.mtx());
    topo_.setGraph(nl, links, /*directed=*/true);
}

void LiveEngine::analyze(const std::map<std::string, RemoteStats>& snap) {
    long now_sec = static_cast<long>(std::time(nullptr));
    double total_w = 0;
    for (auto& [ip, r] : snap) total_w += r.bytes60(now_sec);
    auto routes = map_->routes();
    auto p2p = cap_->p2pPorts();
    std::vector<std::string> tracked;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        tracked = tracked_;
    }
    auto isReal = [&](const Path& p, const std::string& d) {
        std::vector<Segment> segs;
        if (!map_->plan(p, segs)) return false;
        int active = 0;
        for (auto& s : segs) {
            if (s.passive) continue;
            if (s.route_dst != d) return false;
            ++active;
        }
        return active <= 1;
    };
    auto countPaths = [&](const std::string& src, const std::string& dst, int limit) {
        int count = 0, steps = 0;
        std::set<std::string> seen{src};
        std::function<void(const std::string&)> dfs = [&](const std::string& u) {
            if (count >= limit || ++steps > 50000) return;
            if (u == dst) { ++count; return; }
            for (auto& v : topo_.neighbours(u)) {
                if (seen.count(v)) continue;
                seen.insert(v); dfs(v); seen.erase(v);
            }
        };
        dfs(src);
        return count;
    };

    json dests = json::array();
    double wsum = 0, wlat = 0, wJ = 0, wG = 0, wGp = 0, wGpw = 0, wJp = 0, wJpw = 0, wcov = 0;
    int nan = 0;
    double vsum = 0, vlat = 0, vG = 0, vJ = 0;
    int vn = 0;
    for (auto& d : tracked) {
        auto rs = snap.find(d);
        double w = rs != snap.end() ? rs->second.bytes60(now_sec) : 0.0;
        bool anchor = std::find(cfg_.anchors.begin(), cfg_.anchors.end(), d) != cfg_.anchors.end();
        json jd;
        jd["ip"] = d;
        jd["anchor"] = anchor && w <= 0;
        jd["family"] = d.find(':') != std::string::npos ? 6 : 4;
        jd["bytes60"] = w;
        jd["share"] = total_w > 0 ? w / total_w : 0.0;
        if (rs != snap.end()) {
            const RemoteStats& r = rs->second;
            jd["name"] = !r.sni.empty() ? r.sni : r.dns_name;
            jd["app"] = LiveCapture::appOf(r, p2p);
            jd["rate_mbps"] = r.rate_in_mbps + r.rate_out_mbps;
            jd["rate_in_mbps"] = r.rate_in_mbps;
            jd["rate_out_mbps"] = r.rate_out_mbps;
            jd["tcp_handshake_rtt_ms"] = num(r.initial_rtt_ms > 0 ? r.initial_rtt_ms : kNaN);
            jd["ack_rtt_ms"] = num(r.ack_rtt_ema_ms > 0 ? r.ack_rtt_ema_ms : kNaN);
            jd["ttl_hops"] = r.est_hops;
            jd["retrans"] = r.retrans;
            jd["packets"] = r.pk_in + r.pk_out;
        } else {
            jd["name"] = ""; jd["app"] = anchor ? "anchor (engine reference target)" : "";
            jd["rate_mbps"] = 0.0;
        }
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            auto rn = rdns_.find(d);
            jd["rdns"] = rn != rdns_.end() ? rn->second : "";
        }
        auto ri = routes.find(d);
        if (ri != routes.end()) {
            const RouteRec& r = ri->second;
            jd["reached"] = r.reached();
            jd["dest_ttl"] = r.dest_ttl;
            jd["last_resp_ttl"] = r.last_resp_ttl;
            double echo = kNaN;
            if (r.reached()) {
                auto ht = r.hops.find(r.dest_ttl);
                if (ht != r.hops.end()) {
                    auto h = ht->second.find(d);
                    if (h != ht->second.end()) echo = h->second.rtt_ema;
                }
            }
            jd["echo_rtt_ms"] = num(echo);
        }
        Path real = map_->primaryRoute(d);
        jd["route"] = real;

        std::vector<AlgoResult> res;
        std::vector<PathMetrics> pms;
        int npaths = 0;
        bool ok = false;
        {
            std::lock_guard<std::mutex> lk(topo_.mtx());
            bool in_graph = real.size() >= 2 && topo_.link(real[real.size() - 2], real.back()) != nullptr;
            if (in_graph) {
                for (Algo a : {Algo::Dijkstra, Algo::AStar, Algo::ACO, Algo::GA}) {
                    res.push_back(router_->run(a, kPc, d));
                    pms.push_back(pathMetrics(topo_, res.back().path));
                }
                npaths = countPaths(kPc, d, 200);
                ok = !res[0].path.empty();
            }
        }
        if (!ok) {
            jd["status"] = ri == routes.end() ? "waiting for first probe sweep" : "route not complete yet";
            dests.push_back(jd);
            continue;
        }
        jd["status"] = "ok";
        jd["paths_in_graph"] = npaths;
        std::set<Path> distinct;
        json algs = json::array();
        std::vector<double> rtt(4), G(4);
        for (size_t i = 0; i < res.size(); ++i) {
            const auto& pm = pms[i];
            rtt[i] = 2.0 * pm.delay_ms;
            G[i] = eval_->goodness(pm.hops, pm.bottleneck_bw, rtt[i], pm.efficiency);
            if (!res[i].path.empty()) distinct.insert(res[i].path);
            algs.push_back({{"algorithm", algoName(res[i].algo)}, {"path", res[i].path},
                            {"J", num(res[i].J)}, {"rtt_pred_ms", num(rtt[i])}, {"goodness_pred", num(G[i])},
                            {"hops", pm.hops}, {"loss", pm.loss}, {"bottleneck_bw_mbps", pm.bottleneck_bw},
                            {"efficiency", pm.efficiency}, {"throughput_mbps", pm.throughput},
                            {"w_link_sum", pm.w_link_sum}, {"runtime_ms", res[i].runtime_ms},
                            {"hypothetical", !isReal(res[i].path, d)}});
        }
        jd["algorithms"] = algs;
        jd["distinct_paths"] = distinct.size();
        // engine candidate: lowest J(P); Dijkstra wins ties
        size_t c = 0;
        for (size_t i = 1; i < res.size(); ++i)
            if (std::isfinite(res[i].J) && res[i].J < res[c].J - 1e-9) c = i;
        double lat_pct = rtt[0] > 0 ? 100.0 * (rtt[0] - rtt[c]) / rtt[0] : 0.0;
        double dG = G[c] - G[0], dJ = res[0].J - res[c].J;
        json pred = {{"candidate", algoName(res[c].algo)}, {"candidate_path", res[c].path},
                     {"latency_pct", lat_pct}, {"rtt_dijkstra_ms", rtt[0]}, {"rtt_candidate_ms", rtt[c]},
                     {"goodness_delta", dG}, {"J_delta", dJ},
                     {"goodness_pct", std::fabs(G[0]) >= 0.25 ? num(100.0 * dG / std::fabs(G[0])) : json(nullptr)},
                     {"J_pct", std::fabs(res[0].J) >= 0.25 ? num(100.0 * dJ / std::fabs(res[0].J)) : json(nullptr)}};
        jd["predicted"] = pred;
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            DestState& ds = dest_[d];
            if (!ds.dl) ds.dl = std::make_unique<DecisionLayer>(cfg_.decision);
            bool valid = false;
            if (!ds.pick_path.empty()) {
                std::lock_guard<std::mutex> lk2(topo_.mtx());
                valid = pathMetrics(topo_, ds.pick_path).valid;
            }
            if (!valid) { ds.pick = Algo::Dijkstra; ds.pick_path = res[0].path; }
            ds.distinct = static_cast<int>(distinct.size());
            ds.weight = w;
            jd["pick"] = {{"algorithm", algoName(ds.pick)}, {"path", ds.pick_path}};
            jd["tests"] = ds.tests;
            jd["verified"] = json::parse(ds.verified);
            if (!jd["verified"].is_null()) {
                double vw = w > 0 ? w : 0.0;
                if (total_w <= 0) vw = 1.0;
                if (vw > 0) {
                    auto& v = jd["verified"];
                    vsum += vw; ++vn;
                    vlat += vw * v.value("latency_pct", 0.0);
                    vG += vw * v.value("goodness_delta", 0.0);
                    vJ += vw * v.value("J_delta", 0.0);
                }
            }
        }
        double ww = total_w > 0 ? w : 1.0;
        if (ww > 0) {
            ++nan;
            wsum += ww; wlat += ww * lat_pct; wG += ww * dG; wJ += ww * dJ; wcov += w;
            if (pred["goodness_pct"].is_number()) { wGp += ww * pred["goodness_pct"].get<double>(); wGpw += ww; }
            if (pred["J_pct"].is_number()) { wJp += ww * pred["J_pct"].get<double>(); wJpw += ww; }
        }
        dests.push_back(jd);
    }
    json imp;
    imp["predicted"] = {{"n", nan}, {"weighted_by_traffic", total_w > 0},
                        {"latency_pct", wsum > 0 ? num(wlat / wsum) : json(nullptr)},
                        {"goodness_delta", wsum > 0 ? num(wG / wsum) : json(nullptr)},
                        {"J_delta", wsum > 0 ? num(wJ / wsum) : json(nullptr)},
                        {"goodness_pct", wGpw > 0 ? num(wGp / wGpw) : json(nullptr)},
                        {"J_pct", wJpw > 0 ? num(wJp / wJpw) : json(nullptr)},
                        {"traffic_coverage", total_w > 0 ? num(wcov / total_w) : json(nullptr)}};
    imp["verified"] = {{"n", vn},
                       {"latency_pct", vsum > 0 ? num(vlat / vsum) : json(nullptr)},
                       {"goodness_delta", vsum > 0 ? num(vG / vsum) : json(nullptr)},
                       {"J_delta", vsum > 0 ? num(vJ / vsum) : json(nullptr)}};
    json a = {{"destinations", dests}, {"improvement", imp}, {"total_bytes60", total_w},
              {"t", now_s() - t_start_}};
    std::lock_guard<std::mutex> lk(state_mtx_);
    analysis_ = a.dump();
}

void LiveEngine::sweepLoop() {
    while (running_) {
        double t0 = now_s();
        try {
            auto snap = cap_->snapshot();
            auto targets = chooseTargets(snap);
            if (!targets.empty()) map_->sweep(targets, snap);
            long sw = map_->sweeps();
            if (sw == cfg_.warmup_sweeps)
                log("warm-up done (" + std::to_string(sw) + " sweeps): start-up link delays frozen as Dijkstra costs");
            // reverse DNS of new routers / hosts (Windows resolver, async)
            std::vector<std::string> ask;
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                rdns_ = wp_.rdns();
                for (auto& n : map_->nodes())
                    if (n != kPc && !rdns_asked_.count(n) && ask.size() < 40) { ask.push_back(n); rdns_asked_.insert(n); }
                wlan_ = wp_.wlanJson();
            }
            wp_.requestRdns(ask);
            if (sw % 6 == 1) wp_.requestWlan();
            exportGraph(snap);
            analyze(snap);
            std::set<std::string> keep(targets.begin(), targets.end());
            map_->forget(keep, cfg_.max_routes);
            // timeline (one line per sweep)
            json tl;
            tl["t"] = now_s() - t_start_;
            tl["wall"] = wallNow();
            auto tot = cap_->totals();
            tl["in_mbps"] = tot.rate_in_mbps; tl["out_mbps"] = tot.rate_out_mbps; tl["pps"] = tot.pps;
            {
                std::lock_guard<std::mutex> lk(state_mtx_);
                json a = json::parse(analysis_);
                tl["improvement"] = a["improvement"];
                for (auto& d : a["destinations"]) {
                    json x;
                    x["share"] = d.value("share", 0.0);
                    x["echo_rtt_ms"] = d.contains("echo_rtt_ms") ? d["echo_rtt_ms"] : json(nullptr);
                    if (d.contains("predicted")) {
                        x["pred_latency_pct"] = d["predicted"]["latency_pct"];
                        x["rtt_dijkstra_ms"] = d["predicted"]["rtt_dijkstra_ms"];
                        x["rtt_candidate_ms"] = d["predicted"]["rtt_candidate_ms"];
                    }
                    tl["dests"][d["ip"].get<std::string>()] = x;
                }
            }
            std::lock_guard<std::mutex> lk(log_mtx_);
            timeline_ << tl.dump() << std::endl;
        } catch (const std::exception& e) {
            log(std::string("[sweep] ") + e.what());
        }
        while (running_ && now_s() - t0 < cfg_.sweep_period_s)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

std::string LiveEngine::checkTrigger(std::string& dst) {
    double t = now_s();
    std::string req = cfg_.results_dir + "/request_tournament";
    std::ifstream rf(req);
    if (rf) {
        std::string want;
        std::getline(rf, want);
        rf.close();
        std::remove(req.c_str());
        while (!want.empty() && (want.back() == '\r' || want.back() == '\n' || want.back() == ' ')) want.pop_back();
        std::lock_guard<std::mutex> lk(state_mtx_);
        if (!want.empty() && dest_.count(want)) { dst = want; return "manual request (dashboard)"; }
        double best = -1;
        for (auto& ip : tracked_) {
            auto& ds = dest_[ip];
            double score = (ds.distinct >= 2 ? 1e12 : 0) + ds.weight;
            if (score > best) { best = score; dst = ip; }
        }
        return dst.empty() ? "" : "manual request (dashboard)";
    }
    if (map_->sweeps() < cfg_.warmup_sweeps) return "";
    if (t - last_tournament_end_ < cfg_.trigger_cooldown_s) return "";
    std::lock_guard<std::mutex> lk(state_mtx_);
    // a destination just got an alternative path: test it once
    for (auto& ip : tracked_) {
        auto& ds = dest_[ip];
        if (ds.distinct >= 2 && !ds.alt_announced && ds.tests == 0) {
            ds.alt_announced = true;
            dst = ip;
            return "alternative path found";
        }
    }
    if (t - last_periodic_ >= cfg_.tournament_period_s) {
        last_periodic_ = t;
        double best = -1;
        for (auto& ip : tracked_) {
            auto& ds = dest_[ip];
            if (ds.distinct < 2) continue;
            double score = (ds.weight + 1.0) / (1.0 + ds.tests);
            if (score > best) { best = score; dst = ip; }
        }
        if (!dst.empty()) return "periodic";
    }
    return "";
}

bool LiveEngine::composite(std::vector<Arm>& arms, const std::vector<std::vector<Segment>>& plans,
                           const std::function<bool(int, int, bool)>& progress) {
    const int A = static_cast<int>(arms.size());
    const ProbeConfig& pc = cfg_.probe;
    for (auto& a : arms) { a.frames.assign(pc.frames, FrameStats{}); a.sent = a.recv = 0; }
    std::vector<double> rtt_sum(A, 0.0);
    for (int r = 0; r < pc.frames; ++r) {
        for (int k = 0; k < A; ++k) {
            int ai = (r + k) % A;
            if (progress && !progress(r, ai, false)) return false;
            const auto& segs = plans[ai];
            // one batch = the whole frame: blocks x pings probe sets
            struct Want { int set; int seg; bool start; std::string node; bool echo; };
            std::vector<ProbeSpec> specs;
            std::vector<Want> want;
            int sets = pc.blocks * pc.pings;
            for (int s = 0; s < sets; ++s) {
                double at = s * static_cast<double>(pc.ping_interval_ms);
                for (int g = 0; g < static_cast<int>(segs.size()); ++g) {
                    const Segment& sg = segs[g];
                    if (sg.passive) continue;
                    if (sg.ttl_start > 0) {
                        specs.push_back({sg.route_dst, sg.ttl_start, cfg_.probe_timeout_ms, at});
                        want.push_back({s, g, true, sg.node_start, false});
                    }
                    specs.push_back({sg.route_dst, sg.end_echo ? 64 : sg.ttl_end, cfg_.probe_timeout_ms, at});
                    want.push_back({s, g, false, sg.node_end, sg.end_echo});
                }
            }
            auto rep = wp_.batch(specs);
            // per set, per segment: start / end RTT
            std::vector<std::vector<double>> st(sets, std::vector<double>(segs.size(), kNaN)),
                                             en(sets, std::vector<double>(segs.size(), kNaN));
            for (size_t i = 0; i < rep.size() && i < want.size(); ++i) {
                const ProbeReply& p = rep[i];
                const Want& w = want[i];
                if (!p.ok() || !std::isfinite(p.rtt_ms)) continue;
                bool kind_ok = w.echo ? p.kind == ProbeReply::Echo : p.kind == ProbeReply::TtlExceeded;
                if (!kind_ok || p.from != w.node) continue;      // answered by another router: unusable
                (w.start ? st : en)[w.set][w.seg] = p.rtt_ms;
            }
            std::vector<BlockStats> blocks;
            Arm& arm = arms[ai];
            for (int b = 0; b < pc.blocks; ++b) {
                std::vector<double> comp(pc.pings, kNaN);
                for (int i = 0; i < pc.pings; ++i) {
                    int s = b * pc.pings + i;
                    double sum = 0;
                    bool good = true;
                    for (size_t g = 0; g < segs.size() && good; ++g) {
                        const Segment& sg = segs[g];
                        if (sg.passive) { sum += std::isfinite(sg.passive_ms) ? sg.passive_ms : 0.0; continue; }
                        double a = sg.ttl_start > 0 ? st[s][g] : 0.0, e = en[s][g];
                        if (!std::isfinite(a) || !std::isfinite(e)) { good = false; break; }
                        sum += e - a;
                    }
                    if (good && sum > 0.1) comp[i] = sum;
                }
                BlockStats bs = stats::blockStats(comp, pc.pings);
                arm.sent += pc.pings;
                arm.recv += bs.recv;
                for (double x : comp) if (std::isfinite(x)) rtt_sum[ai] += x;
                blocks.push_back(bs);
            }
            arm.frames[r] = stats::frameStats(blocks, r);
            std::ostringstream os;
            os << "  round " << (r + 1) << " " << arm.label << " [" << pathStr(arm.path) << "] valid_blocks="
               << arm.frames[r].valid_blocks << "/" << pc.blocks << " (~"
               << std::setprecision(4) << std::pow(10.0, arm.frames[r].value) << " ms)";
            log(os.str());
            if (progress && !progress(r, ai, true)) return false;
        }
    }
    for (int i = 0; i < A; ++i) arms[i].mean_rtt_ms = arms[i].recv ? rtt_sum[i] / arms[i].recv : kNaN;
    return true;
}

void LiveEngine::tournament(const std::string& reason, const std::string& d) {
    ++tournaments_;
    double t0 = now_s();
    auto snap = cap_->snapshot();
    std::string name;
    std::string app;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        name = nameOf(d, snap);
    }
    auto rs = snap.find(d);
    app = rs != snap.end() ? LiveCapture::appOf(rs->second, cap_->p2pPorts()) : "anchor";
    log("=== tournament #" + std::to_string(tournaments_) + " (trigger: " + reason + ") destination " + d +
        (name.empty() ? "" : " (" + name + ")") + " ===");

    std::vector<AlgoResult> res;
    std::vector<PathMetrics> pms;
    {
        std::lock_guard<std::mutex> lk(topo_.mtx());
        for (Algo a : {Algo::Dijkstra, Algo::AStar, Algo::ACO, Algo::GA}) {
            res.push_back(router_->run(a, kPc, d));
            pms.push_back(pathMetrics(topo_, res.back().path));
        }
    }
    json jt;
    jt["id"] = tournaments_;
    jt["t"] = t0 - t_start_;
    jt["trigger"] = reason;
    jt["virtual"] = true;
    jt["destination"] = {{"ip", d}, {"name", name}, {"app", app}};
    Algo inc_algo;
    Path inc_path;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        DestState& ds = dest_[d];
        if (!ds.dl) ds.dl = std::make_unique<DecisionLayer>(cfg_.decision);
        if (ds.pick_path.empty() || !pms[0].valid) { ds.pick = Algo::Dijkstra; ds.pick_path = res[0].path; }
        inc_algo = ds.pick; inc_path = ds.pick_path;
    }
    jt["incumbent"] = {{"algorithm", algoName(inc_algo)}, {"path", inc_path}};
    for (size_t i = 0; i < res.size(); ++i) {
        const auto& r = res[i];
        const auto& pm = pms[i];
        std::ostringstream os;
        os << "  " << std::setw(8) << algoName(r.algo) << " path " << pathStr(r.path)
           << "  J=" << std::setprecision(4) << r.J << "  predicted RTT=" << 2 * pm.delay_ms << "ms";
        log(os.str());
        jt["algorithms"].push_back({{"algorithm", algoName(r.algo)}, {"path", r.path},
            {"J", num(r.J)}, {"runtime_ms", r.runtime_ms},
            {"predicted", {{"delay_ms", pm.delay_ms}, {"rtt_ms", 2 * pm.delay_ms}, {"loss", pm.loss},
                           {"bottleneck_bw_mbps", pm.bottleneck_bw}, {"efficiency", pm.efficiency},
                           {"throughput_mbps", pm.throughput}, {"hops", pm.hops}, {"w_link_sum", pm.w_link_sum}}}});
    }
    std::vector<Arm> arms;
    auto armFor = [&](const Path& p) -> Arm* {
        for (auto& a : arms) if (a.path == p) return &a;
        return nullptr;
    };
    arms.push_back(Arm{"", {inc_algo}, inc_path, true});
    for (auto& r : res) {
        if (r.path.empty()) continue;
        if (Arm* a = armFor(r.path)) {
            if (std::find(a->algos.begin(), a->algos.end(), r.algo) == a->algos.end()) a->algos.push_back(r.algo);
        } else {
            arms.push_back(Arm{"", {r.algo}, r.path, false});
        }
    }
    for (auto& a : arms) {
        std::string lbl;
        for (auto al : a.algos) { if (!lbl.empty()) lbl += "+"; lbl += algoName(al); }
        a.label = (a.incumbent ? "[inc] " : "") + lbl;
    }
    auto finish = [&](const std::string& result) {
        jt["result"] = result;
        jt["duration_s"] = now_s() - t0;
        log("  decision: " + result);
        tour_ << jt.dump() << std::endl;
        last_summary_ = jt.dump();
        last_tournament_end_ = now_s();
        std::lock_guard<std::mutex> lk(state_mtx_);
        dest_[d].tests++;
        dest_[d].last_test = now_s() - t_start_;
    };
    if (arms.size() < 2) {
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            dest_[d].verified = json({{"same_path", true}, {"latency_pct", 0.0}, {"goodness_delta", 0.0},
                                      {"J_delta", 0.0}, {"tournament", tournaments_}, {"t", t0 - t_start_}}).dump();
        }
        finish("all algorithms chose the same path; engine = Dijkstra here (0% improvement)");
        return;
    }
    // composite measurement plan per arm
    std::vector<std::vector<Segment>> plans;
    std::vector<Arm> kept;
    std::vector<std::string> plan_keys;
    for (auto& a : arms) {
        std::vector<Segment> segs;
        if (map_->plan(a.path, segs)) {
            // Two paths that differ only inside a stretch where the routers never answered are
            // measured by the very same probes: probing cannot tell them apart, and comparing
            // a measurement with itself would only produce noise. Keep the first (the incumbent).
            std::string key;
            for (auto& g : segs)
                key += g.route_dst + "|" + std::to_string(g.ttl_start) + "-" + std::to_string(g.ttl_end) +
                       (g.end_echo ? "e" : "") + (g.passive ? "p" : "") + ";";
            auto dup = std::find(plan_keys.begin(), plan_keys.end(), key);
            if (dup != plan_keys.end()) {
                size_t k = static_cast<size_t>(dup - plan_keys.begin());
                log("  arm " + a.label + " is measured by exactly the same probes as arm " + kept[k].label +
                    "; probing cannot tell them apart, merged");
                jt["indistinguishable"].push_back({{"arm", a.label}, {"same_as", kept[k].label}});
                continue;
            }
            plan_keys.push_back(key);
            json js = json::array();
            for (auto& s : segs)
                js.push_back({{"route_dst", s.route_dst}, {"ttl_start", s.ttl_start}, {"ttl_end", s.ttl_end},
                              {"from", s.node_start}, {"to", s.node_end}, {"echo", s.end_echo},
                              {"passive", s.passive}, {"passive_ms", num(s.passive_ms)}});
            jt["plans"][a.label] = js;
            plans.push_back(segs);
            kept.push_back(a);
        } else {
            log("  arm " + a.label + " [" + pathStr(a.path) + "] cannot be measured (no route covers it); dropped");
            if (a.incumbent) { finish("incumbent path cannot be measured any more; no decision"); return; }
        }
    }
    arms.swap(kept);
    if (arms.size() < 2) {
        bool merged = jt.contains("indistinguishable");
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            dest_[d].verified = json({{"same_path", false}, {"indistinguishable", merged},
                {"latency_pct", 0.0}, {"goodness_delta", 0.0}, {"J_delta", 0.0}, {"tournament", tournaments_},
                {"t", t0 - t_start_},
                {"note", merged ? "the engine's alternative differs from Dijkstra only where routers never answer; "
                                  "probes cannot measure a difference (reported as 0%)"
                                : "only one path could be measured"}}).dump();
        }
        finish(merged ? "no measurable difference: the alternative paths are indistinguishable by probing (0% verified)"
                      : "only one measurable arm; no decision");
        return;
    }

    log("  probing " + std::to_string(arms.size()) + " arms x " + std::to_string(cfg_.probe.frames) +
        " frames x " + std::to_string(cfg_.probe.blocks) + " blocks x " + std::to_string(cfg_.probe.pings) +
        " composite probe sets");
    json cj;
    cj["id"] = tournaments_;
    cj["trigger"] = reason;
    cj["destination"] = jt["destination"];
    cj["frames_per_arm"] = cfg_.probe.frames;
    for (size_t i = 0; i < arms.size(); ++i)
        cj["arms"].push_back({{"label", arms[i].label}, {"path", arms[i].path}, {"incumbent", arms[i].incumbent},
                              {"segments", plans[i].size()}, {"frames", json::array()}});
    auto progress = [&](int round, int ai, bool done) -> bool {
        if (!done) cj["current"] = {{"round", round + 1}, {"arm", ai}, {"path", arms[ai].path}};
        else {
            const FrameStats& f = arms[ai].frames[round];
            cj["arms"][ai]["frames"].push_back({{"round", round + 1}, {"valid_blocks", f.valid_blocks},
                {"log10_rtt", f.valid ? json(f.value) : json(nullptr)},
                {"rtt_ms", f.valid ? json(std::pow(10.0, f.value)) : json(nullptr)}});
            cj["arms"][ai]["sent"] = arms[ai].sent;
            cj["arms"][ai]["recv"] = arms[ai].recv;
        }
        campaign_ = cj.dump();
        writeStatus("tournament");
        return !g_stop_requested;
    };
    bool complete = composite(arms, plans, progress);
    campaign_ = "{}";
    if (!complete) {
        log("  campaign aborted (stop requested); no decision taken");
        last_tournament_end_ = now_s();
        return;
    }

    // Routers rate-limit the ICMP "time exceeded" they generate. If an arm got almost no
    // complete probe sets, its RTT would be a placeholder, not a measurement: say so and stop.
    for (auto& a : arms) {
        int nf = 0;
        for (auto& f : a.frames) if (f.valid) ++nf;
        if (nf < 3) {
            log("  arm " + a.label + " has only " + std::to_string(nf) + "/" + std::to_string(cfg_.probe.frames) +
                " usable frames (routers on its segments rate-limit ICMP); no decision");
            jt["unmeasurable_arm"] = {{"arm", a.label}, {"valid_frames", nf}};
            finish("no decision: too few probe replies on " + a.label + " (ICMP rate limiting by routers)");
            return;
        }
    }

    // Dual-ANOVA, Goodness, decision (same as the Mininet engine)
    std::vector<std::vector<double>> omni(cfg_.probe.frames);
    for (int r = 0; r < cfg_.probe.frames; ++r)
        for (auto& a : arms) omni[r].push_back(a.frames[r].valid ? a.frames[r].value : kNaN);
    RMResult om = stats::rmAnova(omni);
    auto vec = [&](const Arm& a) {
        std::vector<double> v;
        for (auto& f : a.frames) v.push_back(f.valid ? f.value : kNaN);
        return v;
    };
    std::vector<PairResult> pairs;
    for (size_t i = 1; i < arms.size(); ++i)
        pairs.push_back(stats::pairVsIncumbent(arms[i].label, vec(arms[0]), vec(arms[i]), cfg_.decision.alpha));
    stats::holmBonferroni(pairs);

    std::vector<double> G(arms.size()), Jv(arms.size()), eff(arms.size());
    for (size_t i = 0; i < arms.size(); ++i) {
        PathMetrics pm;
        {
            std::lock_guard<std::mutex> lk(topo_.mtx());
            pm = pathMetrics(topo_, arms[i].path);
            Jv[i] = eval_->J(pm);
        }
        // efficiency: persistent per-link loss from the sweeps (probe-set completion is
        // dominated by routers rate-limiting ICMP, not by data-plane loss)
        eff[i] = pm.efficiency;
        double lat = std::isfinite(arms[i].mean_rtt_ms) ? arms[i].mean_rtt_ms : 1000.0;
        G[i] = eval_->goodness(pm.hops, pm.bottleneck_bw, lat, eff[i]);
        double mw = 0, mb = 0;
        int nf = 0;
        for (auto& f : arms[i].frames) if (f.valid) { mw += f.mean_within; mb += f.var_blocks; ++nf; }
        jt["arms"].push_back({{"label", arms[i].label}, {"path", arms[i].path}, {"incumbent", arms[i].incumbent},
            {"sent", arms[i].sent}, {"recv", arms[i].recv}, {"efficiency", eff[i]},
            {"mean_rtt_ms", lat}, {"ttl_switch_hops", pm.hops}, {"hops", pm.hops},
            {"bottleneck_bw_mbps", pm.bottleneck_bw}, {"throughput_mbps", pm.bottleneck_bw * eff[i]},
            {"goodness", G[i]}, {"J", num(Jv[i])}, {"valid_frames", nf}, {"segments", plans[i].size()},
            {"micro_within_block_var", nf ? mw / nf : 0.0}, {"micro_across_block_var", nf ? mb / nf : 0.0},
            {"frame_log10_rtt", vec(arms[i])}});
        std::ostringstream os;
        os << "  arm " << arms[i].label << " [" << pathStr(arms[i].path) << "] composite RTT="
           << std::setprecision(4) << lat << "ms sets=" << arms[i].recv << "/" << arms[i].sent
           << " segments=" << plans[i].size() << " G=" << G[i];
        log(os.str());
    }
    jt["omnibus_rm_anova"] = {{"F", num(om.F)}, {"df1", om.df1}, {"df2", om.df2}, {"p", om.p},
                              {"eta2_partial", om.eta2_partial}, {"subjects", om.n_subjects}};
    int best = -1;
    Confidence bestC;
    DecisionLayer* dl;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        dl = dest_[d].dl.get();
    }
    for (size_t i = 0; i < pairs.size(); ++i) {
        auto& pr = pairs[i];
        double dG = G[i + 1] - G[0];
        auto outcome = [&](size_t k) {
            return ArmOutcome{arms[k].sent, static_cast<int>(std::lround(arms[k].sent * eff[k])), arms[k].mean_rtt_ms};
        };
        Confidence c = dl->score(pr.rm.eta2_partial, pr.ci_lo, pr.ci_hi, dG, pr.p_holm, outcome(0), outcome(i + 1));
        std::ostringstream os;
        os << "  " << pr.name << " vs incumbent: F(" << pr.rm.df1 << "," << pr.rm.df2 << ")="
           << std::setprecision(4) << pr.rm.F << " p_holm=" << pr.p_holm << " eta2p=" << pr.rm.eta2_partial
           << " RTT ratio=" << pr.ratio << " CI[" << pr.ratio_lo << "," << pr.ratio_hi << "] dG=" << dG
           << " -> C=" << c.C << (c.passes ? " PASS" : "");
        log(os.str());
        jt["tests"].push_back({{"challenger", pr.name}, {"F", num(pr.rm.F)}, {"df1", pr.rm.df1}, {"df2", pr.rm.df2},
            {"p", pr.rm.p}, {"p_holm", pr.p_holm}, {"eta2_partial", pr.rm.eta2_partial},
            {"mean_diff_log10", pr.mean_diff}, {"ci_log10", {pr.ci_lo, pr.ci_hi}},
            {"rtt_ratio", pr.ratio}, {"rtt_ratio_ci", {pr.ratio_lo, pr.ratio_hi}}, {"delta_goodness", dG},
            {"confidence", {{"s_eta", c.s_eta}, {"s_ci", c.s_ci}, {"s_g", c.s_g}, {"C", c.C},
                            {"significant", c.significant}, {"passes", c.passes}, {"constraint", c.constraint}}}});
        if (c.passes && (best < 0 || c.C > bestC.C)) { best = static_cast<int>(i); bestC = c; }
    }
    std::string outcome;
    int pick_arm = 0;
    if (best < 0) {
        outcome = "keep " + std::string(algoName(inc_algo)) + " (no challenger passed)";
    } else if (!dl->dwellExpired(now_s())) {
        std::ostringstream os;
        os << "keep " << algoName(inc_algo) << " (winner " << arms[best + 1].label << " blocked by dwell timer, "
           << std::setprecision(3) << dl->dwellRemaining(now_s()) << "s left)";
        outcome = os.str();
    } else {
        pick_arm = best + 1;
        const Arm& w = arms[pick_arm];
        Algo algo = w.algos.front();
        {
            std::lock_guard<std::mutex> lk(state_mtx_);
            dest_[d].pick = algo;
            dest_[d].pick_path = w.path;
        }
        dl->markSwap(now_s());
        ++swaps_;
        std::ostringstream os;
        os << "WOULD SWITCH " << algoName(inc_algo) << " [" << pathStr(inc_path) << "] -> " << algoName(algo)
           << " [" << pathStr(w.path) << "]  C=" << std::setprecision(3) << bestC.C << " (virtual: PC routing unchanged)";
        outcome = os.str();
        jt["swap"] = {{"from", algoName(inc_algo)}, {"to", algoName(algo)}, {"path", w.path}, {"C", bestC.C},
                      {"virtual", true}};
    }
    // verified improvement of the engine's choice over Dijkstra (same campaign)
    int dj = -1;
    for (size_t i = 0; i < arms.size(); ++i)
        if (std::find(arms[i].algos.begin(), arms[i].algos.end(), Algo::Dijkstra) != arms[i].algos.end()) dj = static_cast<int>(i);
    json vd;
    vd["tournament"] = tournaments_;
    vd["t"] = t0 - t_start_;
    vd["engine_algorithm"] = algoName(arms[pick_arm].algos.front());
    vd["engine_path"] = arms[pick_arm].path;
    if (dj < 0) {
        vd["note"] = "Dijkstra's path was not measurable";
    } else if (dj == pick_arm) {
        vd["same_path"] = true;
        vd["latency_pct"] = 0.0; vd["goodness_delta"] = 0.0; vd["J_delta"] = 0.0;
        vd["rtt_dijkstra_ms"] = num(arms[dj].mean_rtt_ms);
    } else {
        PairResult pr = stats::pairVsIncumbent("engine vs Dijkstra", vec(arms[dj]), vec(arms[pick_arm]),
                                               cfg_.decision.alpha);
        vd["same_path"] = false;
        vd["latency_pct"] = 100.0 * (1.0 - pr.ratio);
        vd["latency_pct_ci"] = {100.0 * (1.0 - pr.ratio_hi), 100.0 * (1.0 - pr.ratio_lo)};
        vd["rtt_ratio"] = pr.ratio;
        vd["p"] = pr.rm.p;
        vd["F"] = num(pr.rm.F);
        vd["rtt_dijkstra_ms"] = num(arms[dj].mean_rtt_ms);
        vd["rtt_engine_ms"] = num(arms[pick_arm].mean_rtt_ms);
        vd["goodness_delta"] = G[pick_arm] - G[dj];
        vd["J_delta"] = Jv[dj] - Jv[pick_arm];
        if (std::fabs(G[dj]) >= 0.25) vd["goodness_pct"] = 100.0 * (G[pick_arm] - G[dj]) / std::fabs(G[dj]);
        if (std::isfinite(Jv[dj]) && std::fabs(Jv[dj]) >= 0.25) vd["J_pct"] = 100.0 * (Jv[dj] - Jv[pick_arm]) / std::fabs(Jv[dj]);
    }
    jt["vs_dijkstra"] = vd;
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        dest_[d].verified = vd.dump();
    }
    finish(outcome);
}

void LiveEngine::writeStatus(const std::string& phase) {
    std::lock_guard<std::mutex> slk(status_mtx_);
    json st;
    st["t"] = now_s() - t_start_;
    st["phase"] = phase;
    st["mode"] = "live";
    st["iface"] = cfg_.iface;
    st["local_ips"] = cfg_.local_ips;
    st["sweeps"] = map_ ? map_->sweeps() : 0;
    st["warmup_sweeps"] = cfg_.warmup_sweeps;
    st["probes_sent"] = wp_.probesSent();
    st["tournaments"] = tournaments_;
    st["swaps"] = swaps_;
    st["access_mbps"] = cfg_.access_mbps;
    if (cap_) {
        auto c = cap_->totals();
        st["capture"] = {{"lines", c.lines}, {"parsed", c.parsed}, {"packets", c.packets},
                         {"empty_ack_rtt", c.empty_ack_rtt}, {"probe_packets", c.probe_pkts},
                         {"in_mbps", c.rate_in_mbps}, {"out_mbps", c.rate_out_mbps}, {"pps", c.pps},
                         {"v4_mbps", c.rate_v4_mbps}, {"v6_mbps", c.rate_v6_mbps}, {"peak_mbps", c.peak_mbps},
                         {"seconds_since_packet", c.last_packet_t > 0 ? num(now_s() - c.last_packet_t) : json(nullptr)}};
        auto snap = cap_->snapshot();
        auto p2p = cap_->p2pPorts();
        long now_sec = static_cast<long>(std::time(nullptr));
        std::vector<std::pair<double, std::string>> top;
        for (auto& [ip, r] : snap) top.push_back({r.bytes60(now_sec), ip});
        std::sort(top.rbegin(), top.rend());
        json rem = json::array();
        std::lock_guard<std::mutex> lk(state_mtx_);
        for (size_t i = 0; i < top.size() && i < 40; ++i) {
            const RemoteStats& r = snap[top[i].second];
            rem.push_back({{"ip", r.ip}, {"name", nameOf(r.ip, snap)}, {"app", LiveCapture::appOf(r, p2p)},
                           {"bytes60", top[i].first}, {"rate_mbps", r.rate_in_mbps + r.rate_out_mbps},
                           {"packets", r.pk_in + r.pk_out}, {"ttl_hops", r.est_hops},
                           {"tracked", std::find(tracked_.begin(), tracked_.end(), r.ip) != tracked_.end()}});
        }
        st["remotes"] = rem;
        st["remote_hosts"] = snap.size();
        st["p2p_ports"] = p2p.size();
    }
    {
        std::lock_guard<std::mutex> lk(state_mtx_);
        try { st["wlan"] = json::parse(wlan_); } catch (...) { st["wlan"] = json::object(); }
        try { st["analysis"] = json::parse(analysis_); } catch (...) { st["analysis"] = json::object(); }
        st["tracked"] = tracked_;
        if (map_) {
            auto depth = map_->depth();
            auto gws = map_->gateways();
            json nodes = json::array();
            std::set<std::string> dset(tracked_.begin(), tracked_.end());
            for (auto& n : map_->nodes()) {
                std::string kind = n == kPc ? "pc" : gws.count(n) ? "gateway" : dset.count(n) ? "destination" : "router";
                auto rn = rdns_.find(n);
                auto dp = depth.find(n);
                nodes.push_back({{"id", n}, {"kind", kind}, {"depth", dp != depth.end() ? dp->second : -1},
                                 {"rdns", rn != rdns_.end() ? rn->second : ""},
                                 {"private", n != kPc && !isPublicIp(n)}});
            }
            st["nodes"] = nodes;
            json links = json::array();
            for (auto& e : map_->edges()) {
                json routes = json::array();
                for (auto& [dd, kk] : e.route_ttl) routes.push_back(dd);
                links.push_back({{"a", e.u}, {"b", e.v}, {"span", e.span}, {"tail", e.tail},
                                 {"estimated", e.estimated},
                                 {"delay_ms", num(e.delay_ms)}, {"contrib_ms", num(e.contrib_ema)},
                                 {"base_delay_ms", num(e.base_delay_ms)}, {"jitter_ms", e.jitter_ms},
                                 {"loss", num(e.loss)}, {"util", e.util}, {"capacity_mbps", e.capacity_mbps},
                                 {"traffic_mbps", e.traffic_mbps}, {"w_link", num(e.w_link)},
                                 {"samples", e.samples}, {"routes", routes}});
            }
            st["links"] = links;
        }
    }
    try { st["last_tournament"] = json::parse(last_summary_); } catch (...) { st["last_tournament"] = json::object(); }
    try { st["campaign"] = json::parse(campaign_); } catch (...) { st["campaign"] = json::object(); }
    st["wall_time"] = wallNow();
    std::string tmp = cfg_.results_dir + "/status.json.tmp";
    {
        std::ofstream f(tmp);
        f << st.dump();
    }
    std::rename(tmp.c_str(), (cfg_.results_dir + "/status.json").c_str());
}

int LiveEngine::run() {
    t_start_ = now_s();
    wall_start_ = wallNow();
    mkdir(cfg_.results_dir.c_str(), 0755);
    log_.open(cfg_.results_dir + "/engine.log");
    tour_.open(cfg_.results_dir + "/tournaments.jsonl");
    timeline_.open(cfg_.results_dir + "/timeline.jsonl");
    writeMeta(true);
    {   // the dashboard's run list expects a topology file
        std::ofstream f(cfg_.results_dir + "/topology.json");
        f << json({{"mode", "live"}, {"iface", cfg_.iface}, {"local_ips", cfg_.local_ips}}).dump();
    }
    if (!norm_.load(cfg_.normalization)) { log("cannot load " + cfg_.normalization); return 2; }
    eval_ = std::make_unique<PathEvaluator>(norm_, cfg_.cost, cfg_.goodness);
    model_ = std::make_unique<LinkWeightModel>(cfg_.model, cfg_.scaler);
    log("XGBoost W_link regressor loaded (" + cfg_.model + ")");

    char abs[4096];
    std::string script = realpath(cfg_.winprobe.c_str(), abs) ? std::string(abs) : cfg_.winprobe;
    std::string win = shell("wslpath -w '" + script + "' 2>/dev/null");
    if (win.empty()) win = script;
    if (!wp_.start(cfg_.python, win)) {
        log("cannot start the Windows probe helper: " + cfg_.python + " " + win);
        writeMeta(false);
        return 2;
    }
    wp_.requestWlan();
    log("Windows probe helper running (" + win + ")");

    std::set<std::string> locals(cfg_.local_ips.begin(), cfg_.local_ips.end());
    cap_ = std::make_unique<LiveCapture>(locals, cfg_.fifo);
    if (!cap_->start()) { writeMeta(false); return 2; }
    std::string ips;
    for (auto& l : cfg_.local_ips) ips += (ips.empty() ? "" : ", ") + l;
    log("capture FIFO " + cfg_.fifo + " ready; local addresses: " + ips);
    map_ = std::make_unique<NetMap>(wp_, cfg_.max_ttl, cfg_.probes_per_ttl, cfg_.probe_gap_ms, cfg_.probe_timeout_ms);
    router_ = std::make_unique<Router>(topo_, *eval_);
    running_ = true;
    sweep_th_ = std::thread([this] { sweepLoop(); });
    last_periodic_ = now_s();
    writeStatus("warm-up");

    double last_status = 0;
    while (now_s() - t_start_ < cfg_.duration_s && !g_stop_requested) {
        std::string dst;
        std::string why = checkTrigger(dst);
        if (!why.empty() && !dst.empty()) {
            writeStatus("tournament");
            try { tournament(why, dst); } catch (const std::exception& e) { log(std::string("[tournament] ") + e.what()); }
        }
        if (now_s() - last_status > 1.0) {
            writeStatus(map_->sweeps() < cfg_.warmup_sweeps ? "warm-up" : "running");
            last_status = now_s();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    running_ = false;
    if (sweep_th_.joinable()) sweep_th_.join();
    writeStatus("finished");
    cap_->stop();
    wp_.stop();
    writeMeta(false);
    log("finished: " + std::to_string(map_->sweeps()) + " sweeps, " + std::to_string(tournaments_) +
        " tournaments, " + std::to_string(swaps_) + " virtual swaps");
    return 0;
}

}  // namespace are

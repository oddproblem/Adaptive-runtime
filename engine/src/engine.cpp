// engine.cpp
#include "engine.h"

#include <sys/stat.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>

#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

std::atomic<bool> g_stop_requested{false};

// ---------------------------------------------------------------- config ---
EngineConfig EngineConfig::load(const std::string& path) {
    EngineConfig c;
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open config " + path);
    json j = json::parse(f);
    auto s = [&](const char* k, std::string& v) { if (j.contains(k)) v = j[k].get<std::string>(); };
    auto d = [&](const json& o, const char* k, double& v) { if (o.contains(k)) v = o[k].get<double>(); };
    auto i = [&](const json& o, const char* k, int& v) { if (o.contains(k)) v = o[k].get<int>(); };
    s("api", c.api); s("model", c.model); s("scaler", c.scaler); s("normalization", c.normalization);
    s("probe_src", c.probe_src); s("probe_dst", c.probe_dst); s("results_dir", c.results_dir); s("fifo", c.fifo);
    d(j, "duration_s", c.duration_s); d(j, "telemetry_period_s", c.telemetry_period_s);
    i(j, "warmup_sweeps", c.warmup_sweeps); d(j, "tournament_period_s", c.tournament_period_s);
    d(j, "trigger_cooldown_s", c.trigger_cooldown_s);
    d(j, "trigger_loss", c.trigger_loss); d(j, "trigger_util", c.trigger_util);
    d(j, "trigger_rtt_factor", c.trigger_rtt_factor);
    d(j, "goodness_demand_headroom", c.demand_headroom);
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
        i(o, "ping_interval_ms", c.probe.ping_interval_ms); i(o, "block_tail_ms", c.probe.block_tail_ms);
        i(o, "settle_ms", c.probe.settle_ms); }
    return c;
}

// ----------------------------------------------------------------- engine ---
Engine::Engine(EngineConfig cfg)
    : cfg_(std::move(cfg)), http_(cfg_.api, 15000), decision_(cfg_.decision) {}

void Engine::log(const std::string& s) {
    std::ostringstream os;
    os << "[" << std::fixed << std::setprecision(1) << std::setw(6) << (now_s() - t_start_) << "s] " << s;
    std::cout << os.str() << std::endl;
    if (log_) log_ << os.str() << std::endl;
}

static json linkJson(const LinkState& l) {
    auto f = [](double x) { return std::isfinite(x) ? json(x) : json(nullptr); };
    return {{"link", l.a + "-" + l.b}, {"capacity_mbps", l.capacity_mbps},
            {"delay_ms", f(l.delay_ms)}, {"base_delay_ms", f(l.base_delay_ms)},
            {"jitter_ms", l.jitter_ms}, {"loss", l.loss}, {"util", l.util},
            {"avail_bw_mbps", l.availBwMbps()}, {"w_link", f(l.w_link)}};
}

void Engine::writeStatus(const std::string& phase) {
    json st;
    st["t"] = now_s() - t_start_;
    st["phase"] = phase;
    st["active_algorithm"] = algoName(active_algo_);
    st["active_path"] = active_path_;
    st["tournaments"] = tournaments_;
    st["swaps"] = swaps_;
    st["dwell_remaining_s"] = decision_.dwellRemaining(now_s());
    st["telemetry_sweeps"] = telemetry_ ? telemetry_->sweeps() : 0;
    st["flow_mods"] = {{"sent", sdn_ ? sdn_->flowModsSent() : 0}, {"failed", sdn_ ? sdn_->flowModsFailed() : 0}};
    {
        std::lock_guard<std::mutex> lk(topo_.mtx());
        for (auto* l : topo_.links()) st["links"].push_back(linkJson(*l));
    }
    if (ingestion_) {
        st["ingestion"] = {{"lines", ingestion_->lines()}, {"parsed", ingestion_->parsed()},
                           {"empty_ack_rtt", ingestion_->emptyRtt()}};
        for (auto& [ip, p] : ingestion_->snapshot())
            st["ingestion"]["peers"][ip] = {
                {"packets_in", p.packets_in}, {"packets_out", p.packets_out},
                {"estimated_hops", p.estimated_hops}, {"ack_rtt_ema_ms", p.ack_rtt_ema_ms},
                {"ack_rtt_min_ms", p.ack_rtt_min_ms}, {"ack_rtt_samples", p.ack_rtt_samples},
                {"rate_in_mbps", p.rate_in_mbps}, {"rate_out_mbps", p.rate_out_mbps}};
    }
    st["last_tournament"] = json::parse(last_summary_);
    st["campaign"] = json::parse(campaign_);       // live tournament progress ({} if idle)
    st["wall_time"] = std::chrono::duration<double>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::ofstream f(cfg_.results_dir + "/status.json.tmp");
    f << st.dump(2);
    f.close();
    std::rename((cfg_.results_dir + "/status.json.tmp").c_str(), (cfg_.results_dir + "/status.json").c_str());
}

void Engine::installBaseline() {
    // Default protocol: Dijkstra on static (start-up) link delays, a
    // destination-based shortest-path tree towards every user host.
    std::map<std::string, std::map<std::string, Path>> tree;
    for (auto& [hn, h] : topo_.hosts())
        for (auto& sw : topo_.switches()) {
            auto r = router_->dijkstra(sw, h.sw);
            if (!r.path.empty()) tree[hn][sw] = r.path;
        }
    sdn_->installBaselineRouting(tree);
    const Host& s = topo_.host(cfg_.probe_src);
    const Host& d = topo_.host(cfg_.probe_dst);
    active_path_ = router_->dijkstra(s.sw, d.sw).path;
    active_algo_ = Algo::Dijkstra;
    log("baseline Dijkstra routing installed; " + cfg_.probe_src + "->" + cfg_.probe_dst +
        " path " + pathStr(active_path_));
}

double Engine::demandMbps() {
    if (!ingestion_) return 0.0;
    auto snap = ingestion_->snapshot();
    auto it = snap.find(topo_.host(cfg_.probe_dst).ip);
    // rates are only refreshed by new packets: an idle peer has no demand
    if (it == snap.end() || now_s() - it->second.last_seen > 2.5) return 0.0;
    return std::max(it->second.rate_in_mbps, it->second.rate_out_mbps);
}

std::string Engine::checkTrigger() {
    double t = now_s();
    // manual request from the dashboard: a file named "request_tournament"
    std::string req = cfg_.results_dir + "/request_tournament";
    if (std::remove(req.c_str()) == 0) return "manual request (dashboard)";
    if (t - last_tournament_end_ < cfg_.trigger_cooldown_s) return "";
    if (t - last_periodic_ >= cfg_.tournament_period_s) return "periodic";
    // active telemetry on the path currently carrying user traffic
    {
        std::lock_guard<std::mutex> lk(topo_.mtx());
        for (size_t i = 0; i + 1 < active_path_.size(); ++i) {
            const LinkState* l = topo_.link(active_path_[i], active_path_[i + 1]);
            if (!l) continue;
            std::ostringstream os;
            if (l->loss > cfg_.trigger_loss) {
                os << "link " << l->a << "-" << l->b << " loss " << std::setprecision(3) << l->loss;
                return os.str();
            }
            if (l->util > cfg_.trigger_util) {
                os << "link " << l->a << "-" << l->b << " util " << std::setprecision(3) << l->util;
                return os.str();
            }
        }
    }
    // recovery: the offered load fell by half since the last decision, so a faster
    // path that was too narrow for the old load may be usable now
    if (ingestion_ && last_demand_ > 0.5) {
        double now_d = demandMbps();
        // demand ~0 means the traffic ended: nothing left to optimise (and last_demand_
        // stays, so a restart of the traffic at a lower rate is still noticed)
        if (now_d > 0.05 && now_d < 0.5 * last_demand_) {
            std::ostringstream os;
            os << "traffic demand dropped " << std::setprecision(3) << last_demand_ << " -> " << now_d << " Mb/s";
            last_demand_ = now_d;
            return os.str();
        }
    }
    // passive telemetry (tshark ACK RTT towards the probe destination)
    if (ingestion_) {
        const Host& d = topo_.host(cfg_.probe_dst);
        auto snap = ingestion_->snapshot();
        auto it = snap.find(d.ip);
        if (it != snap.end() && it->second.ack_rtt_samples > 200) {
            double ema = it->second.ack_rtt_ema_ms;
            // reference = passive RTT level when the last decision was taken
            if (passive_ref_ms_ < 0) passive_ref_ms_ = ema;
            if (ema > cfg_.trigger_rtt_factor * passive_ref_ms_ && ema > passive_ref_ms_ + 10.0) {
                std::ostringstream os;
                os << "passive ACK RTT " << std::setprecision(4) << ema << "ms vs reference "
                   << passive_ref_ms_ << "ms";
                passive_ref_ms_ = ema;
                return os.str();
            }
        }
    }
    return "";
}

bool Engine::swapTo(Algo algo, const Path& probe_path) {
    // Hot-swap all user traffic between user hosts to the winning algorithm.
    uint64_t cookie = active_cookie_ == 0x30 ? 0x31 : 0x30;   // make-before-break
    std::vector<std::string> names;
    for (auto& [n, h] : topo_.hosts()) names.push_back(n);
    bool ok = true;
    for (size_t i = 0; i < names.size() && ok; ++i)
        for (size_t k = i + 1; k < names.size() && ok; ++k) {
            const Host& a = topo_.host(names[i]);
            const Host& b = topo_.host(names[k]);
            Path p;
            { std::lock_guard<std::mutex> lk(topo_.mtx()); p = router_->run(algo, a.sw, b.sw).path; }
            // the measured path runs probe_src -> probe_dst; match the pair in either order
            if (a.name == cfg_.probe_src && b.name == cfg_.probe_dst) p = probe_path;
            else if (a.name == cfg_.probe_dst && b.name == cfg_.probe_src)
                p.assign(probe_path.rbegin(), probe_path.rend());
            if (!p.empty()) ok = sdn_->installPairPath(cookie, 150, a, b, p, false);
        }
    if (!ok) {   // roll back the half-installed rule family; the old rules stay in force
        sdn_->deleteCookie(cookie);
        return false;
    }
    if (active_cookie_) sdn_->deleteCookie(active_cookie_);
    active_cookie_ = cookie;
    active_algo_ = algo;
    active_path_ = probe_path;
    ++swaps_;
    decision_.markSwap(now_s());
    return true;
}

void Engine::tournament(const std::string& reason) {
    ++tournaments_;
    double t0 = now_s();
    const Host& src = topo_.host(cfg_.probe_src);
    const Host& dst = topo_.host(cfg_.probe_dst);
    log("=== tournament #" + std::to_string(tournaments_) + " (trigger: " + reason + ") ===");

    // 1. compute candidate paths on the live graph
    std::vector<AlgoResult> res;
    {
        std::lock_guard<std::mutex> lk(topo_.mtx());
        for (Algo a : {Algo::Dijkstra, Algo::AStar, Algo::ACO, Algo::GA})
            res.push_back(router_->run(a, src.sw, dst.sw));
    }
    json jt;
    jt["id"] = tournaments_;
    jt["t"] = t0 - t_start_;
    jt["trigger"] = reason;
    jt["incumbent"] = {{"algorithm", algoName(active_algo_)}, {"path", active_path_}};
    for (auto& r : res) {
        std::ostringstream os;
        os << "  " << std::setw(8) << algoName(r.algo) << " path " << pathStr(r.path)
           << "  J=" << std::setprecision(4) << r.J << "  (" << std::setprecision(3) << r.runtime_ms << " ms)";
        log(os.str());
        PathMetrics pm;
        { std::lock_guard<std::mutex> lk(topo_.mtx()); pm = pathMetrics(topo_, r.path); }
        jt["algorithms"].push_back({{"algorithm", algoName(r.algo)}, {"path", r.path},
            {"J", std::isfinite(r.J) ? json(r.J) : json(nullptr)}, {"runtime_ms", r.runtime_ms},
            {"predicted", {{"delay_ms", pm.delay_ms}, {"loss", pm.loss}, {"bottleneck_bw_mbps", pm.bottleneck_bw},
                           {"efficiency", pm.efficiency}, {"throughput_mbps", pm.throughput}, {"hops", pm.hops},
                           {"w_link_sum", pm.w_link_sum}}}});
    }

    // 2. arms: one per distinct path; the installed path is the incumbent
    std::vector<Arm> arms;
    auto armFor = [&](const Path& p) -> Arm* {
        for (auto& a : arms) if (a.path == p) return &a;
        return nullptr;
    };
    arms.push_back(Arm{std::string("incumbent:") + algoName(active_algo_), {active_algo_}, active_path_, true});
    for (auto& r : res) {
        if (r.path.empty()) continue;
        if (Arm* a = armFor(r.path)) {
            if (std::find(a->algos.begin(), a->algos.end(), r.algo) == a->algos.end()) a->algos.push_back(r.algo);
        } else {
            arms.push_back(Arm{algoName(r.algo), {r.algo}, r.path, false});
        }
    }
    for (auto& a : arms) {
        std::string lbl;
        for (auto al : a.algos) { if (!lbl.empty()) lbl += "+"; lbl += algoName(al); }
        a.label = (a.incumbent ? "[inc] " : "") + lbl;
    }
    if (arms.size() < 2) {
        log("  all algorithms agree on the incumbent path " + pathStr(active_path_) + "; nothing to test");
        jt["result"] = "all algorithms chose the incumbent path";
        tour_ << jt.dump() << std::endl;
        last_summary_ = jt.dump();
        last_tournament_end_ = now_s();
        return;
    }

    // 3. interleaved active probing with ICMP-only shadow steering
    ProbeCampaign camp(*sdn_, *prober_, src, dst, cfg_.probe);
    log("  probing " + std::to_string(arms.size()) + " arms x " + std::to_string(cfg_.probe.frames) +
        " frames x " + std::to_string(cfg_.probe.blocks) + " blocks x " + std::to_string(cfg_.probe.pings) + " pings");
    // live progress for the dashboard: arms, frames so far, the arm on the wire
    json cj;
    cj["id"] = tournaments_;
    cj["trigger"] = reason;
    cj["frames_per_arm"] = cfg_.probe.frames;
    for (auto& a : arms)
        cj["arms"].push_back({{"label", a.label}, {"path", a.path}, {"incumbent", a.incumbent},
                              {"frames", json::array()}});
    auto progress = [&](int round, int ai, bool done) -> bool {
        if (!done) {
            cj["current"] = {{"round", round + 1}, {"arm", ai}, {"path", arms[ai].path}};
        } else {
            const FrameStats& f = arms[ai].frames[round];
            cj["arms"][ai]["frames"].push_back({
                {"round", round + 1}, {"valid_blocks", f.valid_blocks},
                {"log10_rtt", f.valid ? json(f.value) : json(nullptr)},
                {"rtt_ms", f.valid ? json(std::pow(10.0, f.value)) : json(nullptr)}});
            cj["arms"][ai]["sent"] = arms[ai].sent;
            cj["arms"][ai]["recv"] = arms[ai].recv;
        }
        campaign_ = cj.dump();
        writeStatus("tournament");
        return !g_stop_requested;
    };
    bool complete = camp.run(arms, [&](const std::string& s) { log(s); }, progress);
    campaign_ = "{}";
    if (!complete) {
        log(camp.error().empty() ? "  campaign aborted (stop requested); no decision taken"
                                 : "  campaign aborted: " + camp.error() + "; no decision taken");
        last_tournament_end_ = now_s();
        return;
    }

    // 4. Dual-ANOVA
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

    // 5. Goodness of each arm from *measured* results
    std::vector<double> G(arms.size());
    const double demand = demandMbps();
    last_demand_ = demand;
    jt["demand_mbps"] = demand;
    for (size_t i = 0; i < arms.size(); ++i) {
        PathMetrics pm;
        { std::lock_guard<std::mutex> lk(topo_.mtx()); pm = pathMetrics(topo_, arms[i].path); }
        double eff = arms[i].sent ? static_cast<double>(arms[i].recv) / arms[i].sent : 0.0;
        double lat = std::isfinite(arms[i].mean_rtt_ms) ? arms[i].mean_rtt_ms : 1000.0;
        double usable_bw = pm.bottleneck_bw;     // capacity beyond the demand is not a benefit
        if (cfg_.demand_headroom > 0 && demand > 0.05)
            usable_bw = std::min(usable_bw, cfg_.demand_headroom * demand);
        G[i] = eval_->goodness(pm.hops, usable_bw, lat, eff);
        double micro_w = 0, micro_b = 0; int nf = 0;
        for (auto& f : arms[i].frames) if (f.valid) { micro_w += f.mean_within; micro_b += f.var_blocks; ++nf; }
        jt["arms"].push_back({{"label", arms[i].label}, {"path", arms[i].path},
            {"incumbent", arms[i].incumbent}, {"sent", arms[i].sent}, {"recv", arms[i].recv},
            {"efficiency", eff}, {"mean_rtt_ms", lat}, {"ttl_switch_hops", arms[i].ttl_hops},
            {"bottleneck_bw_mbps", pm.bottleneck_bw}, {"usable_bw_mbps", usable_bw},
            {"throughput_mbps", pm.bottleneck_bw * eff},
            {"goodness", G[i]}, {"valid_frames", nf},
            {"micro_within_block_var", nf ? micro_w / nf : 0.0},
            {"micro_across_block_var", nf ? micro_b / nf : 0.0},
            {"frame_log10_rtt", vec(arms[i])}});
        std::ostringstream os;
        os << "  arm " << arms[i].label << " [" << pathStr(arms[i].path) << "] RTT=" << std::setprecision(4) << lat
           << "ms delivered=" << arms[i].recv << "/" << arms[i].sent << " TTL-hops=" << arms[i].ttl_hops
           << " BW=" << pm.bottleneck_bw << "Mb/s G=" << G[i];
        log(os.str());
    }
    jt["omnibus_rm_anova"] = {{"F", std::isfinite(om.F) ? json(om.F) : json(nullptr)},
                              {"df1", om.df1}, {"df2", om.df2}, {"p", om.p},
                              {"eta2_partial", om.eta2_partial}, {"subjects", om.n_subjects}};
    {
        std::ostringstream os;
        os << "  omnibus RM-ANOVA: F(" << om.df1 << "," << om.df2 << ")=" << std::setprecision(4) << om.F
           << " p=" << om.p << " eta2p=" << om.eta2_partial;
        log(os.str());
    }

    // 6. decision
    int best = -1; Confidence bestC;
    for (size_t i = 0; i < pairs.size(); ++i) {
        auto& pr = pairs[i];
        double dG = G[i + 1] - G[0];
        ArmOutcome oi{arms[0].sent, arms[0].recv, arms[0].mean_rtt_ms};
        ArmOutcome oc{arms[i + 1].sent, arms[i + 1].recv, arms[i + 1].mean_rtt_ms};
        Confidence c = decision_.score(pr.rm.eta2_partial, pr.ci_lo, pr.ci_hi, dG, pr.p_holm, oi, oc);
        std::ostringstream os;
        os << "  " << pr.name << " vs incumbent: F(" << pr.rm.df1 << "," << pr.rm.df2 << ")="
           << std::setprecision(4) << pr.rm.F << " p=" << pr.rm.p << " p_holm=" << pr.p_holm
           << " eta2p=" << pr.rm.eta2_partial << " RTT ratio=" << pr.ratio
           << " CI[" << pr.ratio_lo << "," << pr.ratio_hi << "] dG=" << dG
           << (c.constraint.empty() ? "" : " constraint=" + c.constraint)
           << " -> C=" << c.C << (c.passes ? " PASS" : "");
        log(os.str());
        jt["tests"].push_back({{"challenger", pr.name},
            {"F", std::isfinite(pr.rm.F) ? json(pr.rm.F) : json(nullptr)}, {"df1", pr.rm.df1}, {"df2", pr.rm.df2},
            {"p", pr.rm.p}, {"p_holm", pr.p_holm}, {"eta2_partial", pr.rm.eta2_partial},
            {"mean_diff_log10", pr.mean_diff}, {"ci_log10", {pr.ci_lo, pr.ci_hi}},
            {"rtt_ratio", pr.ratio}, {"rtt_ratio_ci", {pr.ratio_lo, pr.ratio_hi}},
            {"delta_goodness", dG},
            {"confidence", {{"s_eta", c.s_eta}, {"s_ci", c.s_ci}, {"s_g", c.s_g}, {"C", c.C},
                            {"significant", c.significant}, {"passes", c.passes},
                            {"constraint", c.constraint}}}});
        if (c.passes && (best < 0 || c.C > bestC.C)) { best = static_cast<int>(i); bestC = c; }
    }

    std::string outcome;
    if (best < 0) {
        outcome = "keep " + std::string(algoName(active_algo_)) + " (no challenger passed)";
    } else if (!decision_.dwellExpired(now_s())) {
        std::ostringstream os;
        os << "keep " << algoName(active_algo_) << " (winner " << arms[best + 1].label
           << " blocked by dwell timer, " << std::setprecision(3) << decision_.dwellRemaining(now_s()) << "s left)";
        outcome = os.str();
    } else {
        const Arm& w = arms[best + 1];
        Algo algo = w.algos.front();
        std::string from = algoName(active_algo_), fromPath = pathStr(active_path_);
        if (!swapTo(algo, w.path)) {
            outcome = "keep " + from + " (swap to " + algoName(algo) + " aborted: flow-mod failed, rolled back)";
        } else {
            std::ostringstream os;
            os << "HOT-SWAP " << from << " [" << fromPath << "] -> " << algoName(algo) << " [" << pathStr(w.path)
               << "]  C=" << std::setprecision(3) << bestC.C;
            outcome = os.str();
            jt["swap"] = {{"from", from}, {"to", algoName(algo)}, {"path", w.path}, {"C", bestC.C}};
        }
    }
    log("  decision: " + outcome);
    if (ingestion_) {   // passive reference follows the post-decision state
        auto snap = ingestion_->snapshot();
        auto it = snap.find(dst.ip);
        if (it != snap.end() && it->second.ack_rtt_ema_ms > 0) passive_ref_ms_ = it->second.ack_rtt_ema_ms;
    }
    jt["result"] = outcome;
    jt["duration_s"] = now_s() - t0;
    tour_ << jt.dump() << std::endl;
    last_summary_ = jt.dump();
    last_tournament_end_ = now_s();
}

int Engine::run() {
    t_start_ = now_s();
    mkdir(cfg_.results_dir.c_str(), 0755);
    log_.open(cfg_.results_dir + "/engine.log");
    tour_.open(cfg_.results_dir + "/tournaments.jsonl");

    // topology from the controller
    HttpResponse r;
    for (int i = 0; i < 60; ++i) {
        r = http_.get("/topo");
        if (r.ok()) break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (!r.ok()) { log("controller unreachable at " + cfg_.api); return 2; }
    topo_.load(r.body);
    log("topology: " + std::to_string(topo_.switches().size()) + " switches, " +
        std::to_string(topo_.links().size()) + " links, " + std::to_string(topo_.hosts().size()) +
        " user hosts, " + std::to_string(topo_.monitors().size()) + " monitor hosts");

    if (!norm_.load(cfg_.normalization)) { log("cannot load " + cfg_.normalization); return 2; }
    eval_ = std::make_unique<PathEvaluator>(norm_, cfg_.cost, cfg_.goodness);
    model_ = std::make_unique<LinkWeightModel>(cfg_.model, cfg_.scaler);
    log("XGBoost W_link regressor loaded (" + cfg_.model + ")");
    sdn_ = std::make_unique<SdnController>(http_, topo_);
    router_ = std::make_unique<Router>(topo_, *eval_);

    // telemetry: install per-link monitor flows, then warm up to learn baselines
    sdn_->installMonitorFlows();
    telemetry_ = std::make_unique<LinkTelemetry>(topo_, http_, *model_);
    log("warm-up: " + std::to_string(cfg_.warmup_sweeps) + " telemetry sweeps on the idle network");
    for (int i = 0; i < cfg_.warmup_sweeps; ++i) telemetry_->sweep();
    telemetry_->captureBaseline();
    for (auto* l : topo_.links()) {
        std::ostringstream os;
        os << "  link " << l->a << "-" << l->b << " delay=" << std::setprecision(3) << l->delay_ms
           << "ms loss=" << l->loss << " cap=" << l->capacity_mbps << "Mb/s W_link=" << l->w_link;
        log(os.str());
    }
    installBaseline();

    // passive ingestion on the probe source host
    const Host& src = topo_.host(cfg_.probe_src);
    ingestion_ = std::make_unique<Ingestion>(src.ip, cfg_.fifo);
    ingestion_->start(src.pid, src.name + "-eth0");
    prober_ = std::make_unique<IcmpProber>(src.pid, 0x7a01);
    telemetry_->start(cfg_.telemetry_period_s);
    last_periodic_ = now_s();     // first periodic check after one period
    writeStatus("running");

    double last_status = 0;
    while (now_s() - t_start_ < cfg_.duration_s && !g_stop_requested) {
        std::string why = checkTrigger();
        if (!why.empty()) {
            if (why == "periodic") last_periodic_ = now_s();
            writeStatus("tournament");
            tournament(why);
        }
        if (now_s() - last_status > 1.0) { writeStatus("running"); last_status = now_s(); }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    telemetry_->stop();
    ingestion_->stop();
    writeStatus("finished");
    log("finished: " + std::to_string(tournaments_) + " tournaments, " + std::to_string(swaps_) + " swaps");
    return 0;
}

}  // namespace are

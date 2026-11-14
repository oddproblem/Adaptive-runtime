// telemetry.cpp
#include "telemetry.h"

#include <algorithm>
#include <future>
#include <iostream>

#include "anova.h"
#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

LinkTelemetry::LinkTelemetry(Topology& topo, const HttpClient& http, LinkWeightModel& model,
                             int pings_per_link, double alpha)
    : topo_(topo), http_(http), model_(model), pings_(pings_per_link), alpha_(alpha) {
    uint16_t id = 0x5100;
    for (auto& [name, m] : topo_.monitors())
        probers_[name] = std::make_unique<IcmpProber>(m.pid, id++);
}

LinkTelemetry::~LinkTelemetry() { stop(); }

void LinkTelemetry::sweep() {
    struct Job { LinkState* l; std::future<std::vector<double>> f; };
    std::vector<Job> jobs;
    for (auto* l : topo_.links()) {
        auto ma = probers_.find("m" + l->a.substr(1));
        auto mb = topo_.monitors().find("m" + l->b.substr(1));
        if (ma == probers_.end() || mb == topo_.monitors().end()) continue;
        IcmpProber* pr = ma->second.get();
        std::string dst = mb->second.ip;
        int n = pings_;
        jobs.push_back({l, std::async(std::launch::async, [pr, dst, n] {
            return pr->burst(dst, n, 15, 400); })});
    }
    for (auto& j : jobs) {
        auto rtts = j.f.get();
        std::vector<double> ok;
        for (double r : rtts) if (std::isfinite(r)) ok.push_back(r);
        double rt_loss = 1.0 - static_cast<double>(ok.size()) / rtts.size();
        double oneway_loss = 1.0 - std::sqrt(std::max(0.0, 1.0 - rt_loss));
        std::lock_guard<std::mutex> lk(topo_.mtx());
        LinkState* l = j.l;
        if (!ok.empty()) {
            double d = stats::mean(ok) / 2.0;
            double jit = std::sqrt(stats::variance(ok)) / 2.0;
            if (!std::isfinite(l->delay_ms)) { l->delay_ms = d; l->jitter_ms = jit; }
            else {
                l->delay_ms = alpha_ * d + (1 - alpha_) * l->delay_ms;
                l->jitter_ms = alpha_ * jit + (1 - alpha_) * l->jitter_ms;
            }
        } else if (std::isfinite(l->delay_ms)) {
            l->delay_ms = std::max(l->delay_ms, 500.0);   // link black-holed this sweep
        }
        l->loss = l->samples == 0 ? oneway_loss : alpha_ * oneway_loss + (1 - alpha_) * l->loss;
        l->samples += static_cast<int>(rtts.size());
    }
    portStats();

    // ML inference: W_link for every link in one batch
    std::vector<LinkState*> ls = topo_.links();
    std::vector<std::vector<double>> rows;
    for (auto* l : ls)
        rows.push_back({std::isfinite(l->delay_ms) ? l->delay_ms : 1.0, l->loss,
                        1.0 / std::max(l->availBwMbps(), 0.1)});
    auto w = model_.predict(rows);
    {
        std::lock_guard<std::mutex> lk(topo_.mtx());
        for (size_t i = 0; i < ls.size(); ++i) ls[i]->w_link = w[i];
    }
    ++sweeps_;
}

void LinkTelemetry::portStats() {
    std::map<std::string, json> st;
    double t = now_s();
    for (auto& sw : topo_.switches()) {
        auto r = http_.get("/stats/port/" + sw.substr(1));
        if (!r.ok()) continue;
        try { st[sw] = json::parse(r.body)[sw.substr(1)]; } catch (...) {}
    }
    auto txOf = [&](const std::string& sw, int port) -> double {
        auto it = st.find(sw);
        if (it == st.end()) return -1;
        auto k = std::to_string(port);
        if (!it->second.contains(k)) return -1;
        return it->second[k].value("tx_bytes", -1.0);
    };
    std::lock_guard<std::mutex> lk(topo_.mtx());
    for (auto* l : topo_.links()) {
        double ta = txOf(l->a, l->port_a), tb = txOf(l->b, l->port_b);
        if (ta < 0 || tb < 0) continue;
        if (l->last_stats_t > 0 && l->tx_bytes_a >= 0) {
            double dt = t - l->last_stats_t;
            if (dt > 0.05) {
                double ua = (ta - l->tx_bytes_a) * 8.0 / 1e6 / dt / l->capacity_mbps;
                double ub = (tb - l->tx_bytes_b) * 8.0 / 1e6 / dt / l->capacity_mbps;
                double u = std::clamp(std::max(ua, ub), 0.0, 1.0);
                l->util = alpha_ * u + (1 - alpha_) * l->util;
            }
        }
        l->tx_bytes_a = ta; l->tx_bytes_b = tb; l->last_stats_t = t;
    }
}

void LinkTelemetry::captureBaseline() {
    std::lock_guard<std::mutex> lk(topo_.mtx());
    for (auto* l : topo_.links())
        l->base_delay_ms = std::isfinite(l->delay_ms) ? l->delay_ms : 1.0;
}

void LinkTelemetry::start(double period_s) {
    running_ = true;
    th_ = std::thread([this, period_s] {
        while (running_) {
            double t0 = now_s();
            try { sweep(); } catch (const std::exception& e) {
                std::cerr << "[telemetry] " << e.what() << "\n";
            }
            while (running_ && now_s() - t0 < period_s)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
}

void LinkTelemetry::stop() {
    running_ = false;
    if (th_.joinable()) th_.join();
}

}  // namespace are

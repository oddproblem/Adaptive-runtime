// goodness.cpp
#include "goodness.h"

#include <algorithm>
#include <fstream>
#include <sstream>

#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

bool Normalization::load(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    json j = json::parse(f);
    auto rd = [&](const char* k, ZStat& z) {
        if (j.contains(k)) { z.mean = j[k].at("mean"); z.std = j[k].at("std"); }
    };
    rd("delay_ms", delay_ms); rd("loss", loss); rd("inv_bw", inv_bw); rd("hops", hops);
    rd("bandwidth_mbps", bandwidth_mbps); rd("throughput_mbps", throughput_mbps);
    rd("latency_ms", latency_ms);
    return true;
}

PathMetrics pathMetrics(const Topology& topo, const Path& p) {
    PathMetrics m;
    if (p.size() < 1) return m;
    double keep = 1.0, bott = kInf, delay = 0.0, wl = 0.0;
    int hops = 0;
    for (size_t i = 0; i + 1 < p.size(); ++i) {
        const LinkState* l = topo.link(p[i], p[i + 1]);
        if (!l) return m;                                     // not a real path
        hops += std::max(1, l->span);
        double d = std::isfinite(l->delay_ms) ? l->delay_ms : 0.0;
        delay += d;
        keep *= (1.0 - std::clamp(l->loss, 0.0, 0.999));
        bott = std::min(bott, l->availBwMbps());
        wl += std::isfinite(l->w_link) ? l->w_link : 0.0;
    }
    m.hops = hops;                                            // = links in Mininet (span 1)
    m.delay_ms = delay;
    m.loss = 1.0 - keep;
    m.efficiency = keep;
    // single-switch path: the bottleneck is the host attachment, treat as unconstrained
    m.bottleneck_bw = std::isfinite(bott) ? bott : 1000.0;
    m.throughput = m.bottleneck_bw * m.efficiency;            // bandwidth * efficiency
    m.w_link_sum = wl;
    m.valid = true;
    return m;
}

double PathEvaluator::J(const PathMetrics& m) const {
    if (!m.valid) return kInf;
    double inv_bw = 1.0 / std::max(m.bottleneck_bw, 1e-3);
    return cw_.Wd * n_.delay_ms.z(m.delay_ms)
         + cw_.Wl * n_.loss.z(m.loss)
         + cw_.Wb * n_.inv_bw.z(inv_bw)
         + cw_.Wh * n_.hops.z(static_cast<double>(m.hops));
}

double PathEvaluator::goodness(int hops, double bandwidth_mbps, double latency_ms,
                               double efficiency) const {
    double throughput = bandwidth_mbps * std::clamp(efficiency, 0.0, 1.0);
    return gw_.W_hops    * n_.hops.z(static_cast<double>(hops))
         + gw_.W_bw      * n_.bandwidth_mbps.z(bandwidth_mbps)
         + gw_.W_latency * n_.latency_ms.z(latency_ms)
         + gw_.W_tp      * n_.throughput_mbps.z(throughput);
}

}  // namespace are

// goodness.h - path cost J(P) and path Goodness G (spec 3b, 3d, 3e).
//
// All raw inputs are z-score normalised with statistics taken from the
// training dataset (models/v3/normalization.json) before any weighting, so
// milliseconds, ratios and megabits share one scale.
//
//   Path aggregates (the non-additive part, spec 3e):
//     Delay(P)       = sum of link delays                     (additive)
//     Loss(P)        = 1 - prod(1 - loss_e)                   (multiplicative)
//     BottleneckBW(P)= min over links of available bandwidth  (min, non-additive)
//     Efficiency(P)  = prod(1 - loss_e)                       (delivered fraction)
//     Throughput(P)  = BottleneckBW(P) * Efficiency(P)        (user definition)
//     Hops(P)        = number of switch-switch links
//
//   Cost (minimise, architecture.png):
//     J(P) = Wd*z(Delay) + Wl*z(Loss) + Wb*z(1/BottleneckBW) + Wh*z(Hops)
//
//   Goodness (maximise, spec 3d), evaluated separately from link cost:
//     G = W_hops*z(Hops) + W_bw*z(Bandwidth) + W_latency*z(Latency)
//         + W_tp*z(Throughput)      with Throughput = Bandwidth * Efficiency
#pragma once

#include <string>

#include "common.h"
#include "topology.h"

namespace are {

struct ZStat { double mean = 0.0, std = 1.0;
    double z(double x) const { return std > 1e-12 ? (x - mean) / std : 0.0; } };

struct Normalization {
    ZStat delay_ms, loss, inv_bw, hops, bandwidth_mbps, throughput_mbps, latency_ms;
    bool load(const std::string& path);
};

struct CostWeights { double Wd = 1.0, Wl = 1.0, Wb = 1.0, Wh = 0.3; };
struct GoodnessWeights { double W_hops = -0.5, W_bw = 1.0, W_latency = -1.0, W_tp = 1.0; };

struct PathMetrics {
    double delay_ms = 0.0, loss = 0.0, bottleneck_bw = 0.0, efficiency = 1.0;
    double throughput = 0.0, w_link_sum = 0.0;
    int hops = 0;
    bool valid = false;
};

// Aggregate link state along a switch path.
PathMetrics pathMetrics(const Topology& topo, const Path& p);

class PathEvaluator {
public:
    PathEvaluator(Normalization n, CostWeights cw, GoodnessWeights gw)
        : n_(n), cw_(cw), gw_(gw) {}

    double J(const PathMetrics& m) const;
    double J(const Topology& topo, const Path& p) const { return J(pathMetrics(topo, p)); }

    // Goodness from *measured* campaign results: latency = measured mean RTT,
    // efficiency = measured delivery ratio, bandwidth = bottleneck available BW.
    double goodness(int hops, double bandwidth_mbps, double latency_ms, double efficiency) const;

    const Normalization& norm() const { return n_; }
    const CostWeights& costWeights() const { return cw_; }
    const GoodnessWeights& goodnessWeights() const { return gw_; }

private:
    Normalization n_;
    CostWeights cw_;
    GoodnessWeights gw_;
};

}  // namespace are

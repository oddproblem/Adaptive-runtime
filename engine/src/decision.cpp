// decision.cpp
#include "decision.h"

#include <algorithm>
#include <cmath>

namespace are {

void wilson(int k, int n, double z, double& lo, double& hi) {
    if (n <= 0) { lo = 0.0; hi = 1.0; return; }
    double p = static_cast<double>(k) / n, z2 = z * z;
    double den = 1.0 + z2 / n;
    double c = (p + z2 / (2.0 * n)) / den;
    double h = z * std::sqrt(p * (1 - p) / n + z2 / (4.0 * n * n)) / den;
    lo = std::max(0.0, c - h);
    hi = std::min(1.0, c + h);
}

namespace {
enum class Feasible { Yes, No, Unsure };
Feasible feasibility(const ArmOutcome& a, const DecisionConfig& c) {
    double lo, hi;
    wilson(a.sent - a.recv, a.sent, 1.959963984540054, lo, hi);   // 95% CI of loss ratio
    if (a.recv == 0 || a.mean_rtt_ms > c.rtt_budget_ms || lo > c.loss_budget) return Feasible::No;
    if (hi <= c.loss_budget) return Feasible::Yes;
    return Feasible::Unsure;
}
}  // namespace

Confidence DecisionLayer::score(double eta2, double ci_lo, double ci_hi, double dG, double p_holm,
                                const ArmOutcome& inc, const ArmOutcome& chal) const {
    Confidence c;
    c.s_eta = std::isfinite(eta2) ? std::clamp(eta2, 0.0, 1.0) : 0.0;
    if (ci_hi < 0.0)       c.s_ci = std::min(1.0, -ci_hi / c_.ci_scale);
    else if (ci_lo > 0.0)  c.s_ci = -std::min(1.0, ci_lo / c_.ci_scale);
    else                   c.s_ci = 0.0;

    Feasible fi = feasibility(inc, c_), fc = feasibility(chal, c_);
    if (fc == Feasible::No) {
        c.s_ci = -1.0;
        c.constraint = "violates";
    } else if (fi == Feasible::No && fc == Feasible::Yes) {
        c.s_ci = 1.0;
        c.constraint = "repair";
    }

    // eta^2 is the effect size of the RTT difference. For a repair the effect is
    // the loss separation (below), so equal latency must not zero this term.
    if (c.constraint == "repair") c.s_eta = 1.0;
    c.s_g = std::isfinite(dG) ? std::clamp(dG / c_.g_scale, -1.0, 1.0) : 0.0;
    c.C = c_.w_eta * c.s_eta + c_.w_ci * c.s_ci + c_.w_g * c.s_g;
    // The RTT ANOVA cannot see packet loss, so with equal latency its p-value is
    // never significant and a lossy incumbent would never be abandoned. A
    // repair is significant on its own evidence: the incumbent's loss is above
    // the budget (Wilson 95% lower bound) and the challenger's is within it
    // (Wilson 95% upper bound), which is what feasibility() already established.
    c.significant = (p_holm < c_.alpha) || c.constraint == "repair";
    c.passes = c.significant && c.C > c_.threshold;
    return c;
}

}  // namespace are

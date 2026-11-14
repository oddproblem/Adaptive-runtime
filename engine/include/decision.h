// decision.h - decision layer (spec 6).
//
// Never swaps on p < 0.05 alone. For each challenger arm:
//   s_eta = partial eta^2 of the RM-ANOVA                       in [0,1]
//   s_ci  = from the 95% CI of the paired log10-RTT difference:
//             CI entirely below 0 (challenger faster)  -> +min(1, -ci_hi/ci_scale)
//             CI entirely above 0 (challenger slower)  -> -min(1,  ci_lo/ci_scale)
//             CI contains 0                            ->  0
//   s_g   = clamp(dG / g_scale, -1, 1),  dG = Goodness(chal) - Goodness(inc)
//   C     = w_eta*s_eta + w_ci*s_ci + w_g*s_g
// Swap iff  C > threshold  AND  Holm-adjusted p < alpha  AND  dwell expired.
#pragma once

#include <algorithm>
#include <string>

namespace are {

struct DecisionConfig {
    double w_eta = 0.40, w_ci = 0.35, w_g = 0.25;
    double ci_scale = 0.05;      // log10 units: 0.05 = ~11% RTT change
    double g_scale = 1.0;        // z units of Goodness
    double threshold = 0.70;
    double alpha = 0.05;
    double dwell_s = 30.0;
    // multi-constraint feasibility (QoS budgets) on the measured probe results
    double loss_budget = 0.03;   // round-trip probe loss ratio
    double rtt_budget_ms = 150;  // mean RTT
};

// Measured outcome of one arm, for the constraint check.
struct ArmOutcome {
    int sent = 0, recv = 0;
    double mean_rtt_ms = 0;
};

// Wilson score interval for a proportion
void wilson(int k, int n, double z, double& lo, double& hi);

struct Confidence {
    double s_eta = 0, s_ci = 0, s_g = 0, C = 0;
    bool significant = false;
    bool passes = false;         // C > thr and significant (dwell checked separately)
    std::string constraint;      // "", "repair" or "violates"
};

class DecisionLayer {
public:
    explicit DecisionLayer(DecisionConfig c) : c_(c) {}
    // Feasibility first (multi-constrained routing): an arm whose measured
    // loss is significantly above the budget (Wilson lower bound > budget) is
    // infeasible. If the incumbent is infeasible and the challenger is
    // significantly within budget, the latency CI cannot veto the repair
    // (s_ci = +1). An infeasible challenger can never win (s_ci = -1).
    Confidence score(double eta2, double ci_lo, double ci_hi, double dG, double p_holm,
                     const ArmOutcome& incumbent, const ArmOutcome& challenger) const;
    bool dwellExpired(double now) const { return now - last_swap_ >= c_.dwell_s; }
    double dwellRemaining(double now) const { return std::max(0.0, c_.dwell_s - (now - last_swap_)); }
    void markSwap(double now) { last_swap_ = now; }
    const DecisionConfig& cfg() const { return c_; }

private:
    DecisionConfig c_;
    double last_swap_ = -1e9;
};

}  // namespace are

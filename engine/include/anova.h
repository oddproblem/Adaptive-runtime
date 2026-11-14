// anova.h - Dual-ANOVA statistical arbitrator (spec section 5).
//
// Step 1 (micro-variance): variance of log10(RTT) among the >=3 replies inside
//         each block, and variance of the 5 block means inside each frame.
// Step 2 (macro-variance): repeated-measures ANOVA across frames. The
//         "subject" is the interleaving round r = 1..10: in every round each
//         algorithm got one frame back-to-back, so ambient drift is shared
//         within a round and removed from the error term.
// Multi-group: Holm-Bonferroni over the challenger-vs-incumbent tests.
// Outputs: F, df, exact p, partial eta^2, 95% CI of the paired difference.
#pragma once

#include <string>
#include <vector>

namespace are {

struct BlockStats {
    int sent = 0, recv = 0;
    bool valid = false;            // recv >= 3
    double mean_log = 0.0;         // mean log10(rtt_ms) of replies
    double var_log = 0.0;          // within-block variance (micro, step 1a)
};

struct FrameStats {
    int round = 0;
    int valid_blocks = 0;
    double value = 0.0;            // mean of valid block means (log10 ms)
    double var_blocks = 0.0;       // across-block variance (micro, step 1b)
    double mean_within = 0.0;      // mean within-block variance
    bool valid = false;            // >= 1 valid block
};

struct RMResult {
    double F = 0.0;
    int df1 = 0, df2 = 0;
    double p = 1.0;
    double eta2_partial = 0.0;
    int n_subjects = 0;
};

struct PairResult {
    std::string name;              // challenger algorithm
    RMResult rm;                   // k = 2 repeated-measures ANOVA
    double p_holm = 1.0;           // Holm-Bonferroni adjusted
    double mean_diff = 0.0;        // challenger - incumbent, log10 ms (<0 = faster)
    double ci_lo = 0.0, ci_hi = 0.0;   // 95% CI on mean_diff
    double ratio = 1.0;            // 10^mean_diff  (RTT ratio)
    double ratio_lo = 1.0, ratio_hi = 1.0;
};

namespace stats {

double mean(const std::vector<double>& v);
double variance(const std::vector<double>& v);   // sample (n-1)

BlockStats blockStats(const std::vector<double>& rtts_ms, int sent);
FrameStats frameStats(const std::vector<BlockStats>& blocks, int round);

// Regularised incomplete beta I_x(a,b)
double betai(double a, double b, double x);
// Upper tail of F(df1, df2)
double fSurvival(double F, int df1, int df2);
// Two-sided t critical value t_{1-alpha/2, df}
double tCrit(double alpha, int df);

// data[subject][condition]; subjects with any NaN are dropped (listwise)
RMResult rmAnova(const std::vector<std::vector<double>>& data);

// Paired test of challenger vs incumbent on matching subjects.
PairResult pairVsIncumbent(const std::string& name,
                           const std::vector<double>& incumbent,
                           const std::vector<double>& challenger,
                           double alpha = 0.05);

// Holm-Bonferroni step-down; writes p_holm in place.
void holmBonferroni(std::vector<PairResult>& tests);

}  // namespace stats
}  // namespace are

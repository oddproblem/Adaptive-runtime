// anova.cpp - exact distributions (no approximation tables) + RM-ANOVA.
#include "anova.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "common.h"

namespace are {
namespace stats {

double mean(const std::vector<double>& v) {
    if (v.empty()) return kNaN;
    return std::accumulate(v.begin(), v.end(), 0.0) / static_cast<double>(v.size());
}

double variance(const std::vector<double>& v) {
    if (v.size() < 2) return 0.0;
    double m = mean(v), s = 0.0;
    for (double x : v) s += (x - m) * (x - m);
    return s / static_cast<double>(v.size() - 1);
}

BlockStats blockStats(const std::vector<double>& rtts_ms, int sent) {
    BlockStats b;
    b.sent = sent;
    std::vector<double> logs;
    for (double r : rtts_ms)
        if (std::isfinite(r) && r > 0.0) logs.push_back(std::log10(r));   // log-transform
    b.recv = static_cast<int>(logs.size());
    b.valid = b.recv >= 3;                         // spec validity constraint
    if (b.valid) {
        b.mean_log = mean(logs);
        b.var_log = variance(logs);
    }
    return b;
}

FrameStats frameStats(const std::vector<BlockStats>& blocks, int round) {
    FrameStats f;
    f.round = round;
    std::vector<double> means, within;
    for (auto& b : blocks) {
        if (!b.valid) continue;                    // invalid blocks are discarded
        means.push_back(b.mean_log);
        within.push_back(b.var_log);
    }
    f.valid_blocks = static_cast<int>(means.size());
    // invalid blocks are discarded; a frame is usable if any block survived
    // (heavy loss still shows up through Efficiency in the Goodness term)
    f.valid = f.valid_blocks >= 1;
    if (f.valid_blocks > 0) {
        f.value = mean(means);
        f.var_blocks = variance(means);
        f.mean_within = mean(within);
    }
    return f;
}

// ---- incomplete beta (Numerical Recipes continued fraction, Lentz) ---------
static double betacf(double a, double b, double x) {
    const int MAXIT = 300;
    const double EPS = 3e-14, FPMIN = 1e-300;
    double qab = a + b, qap = a + 1.0, qam = a - 1.0;
    double c = 1.0, d = 1.0 - qab * x / qap;
    if (std::fabs(d) < FPMIN) d = FPMIN;
    d = 1.0 / d;
    double h = d;
    for (int m = 1; m <= MAXIT; ++m) {
        int m2 = 2 * m;
        double aa = m * (b - m) * x / ((qam + m2) * (a + m2));
        d = 1.0 + aa * d; if (std::fabs(d) < FPMIN) d = FPMIN;
        c = 1.0 + aa / c; if (std::fabs(c) < FPMIN) c = FPMIN;
        d = 1.0 / d; h *= d * c;
        aa = -(a + m) * (qab + m) * x / ((a + m2) * (qap + m2));
        d = 1.0 + aa * d; if (std::fabs(d) < FPMIN) d = FPMIN;
        c = 1.0 + aa / c; if (std::fabs(c) < FPMIN) c = FPMIN;
        d = 1.0 / d;
        double del = d * c;
        h *= del;
        if (std::fabs(del - 1.0) < EPS) break;
    }
    return h;
}

double betai(double a, double b, double x) {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    double lbt = std::lgamma(a + b) - std::lgamma(a) - std::lgamma(b) +
                 a * std::log(x) + b * std::log(1.0 - x);
    double bt = std::exp(lbt);
    if (x < (a + 1.0) / (a + b + 2.0)) return bt * betacf(a, b, x) / a;
    return 1.0 - bt * betacf(b, a, 1.0 - x) / b;
}

double fSurvival(double F, int df1, int df2) {
    if (!(F > 0.0)) return 1.0;
    if (!std::isfinite(F)) return 0.0;
    double x = df2 / (df2 + df1 * F);
    return betai(0.5 * df2, 0.5 * df1, x);         // P(F' > F)
}

static double tTwoSided(double t, int df) {         // P(|T| > t)
    double x = df / (df + t * t);
    return betai(0.5 * df, 0.5, x);
}

double tCrit(double alpha, int df) {
    double lo = 0.0, hi = 1000.0;
    for (int i = 0; i < 200; ++i) {                 // bisection on monotone tail
        double mid = 0.5 * (lo + hi);
        if (tTwoSided(mid, df) > alpha) lo = mid; else hi = mid;
    }
    return 0.5 * (lo + hi);
}

RMResult rmAnova(const std::vector<std::vector<double>>& data) {
    RMResult r;
    std::vector<std::vector<double>> rows;
    for (auto& row : data) {
        bool ok = !row.empty();
        for (double x : row) if (!std::isfinite(x)) ok = false;
        if (ok) rows.push_back(row);
    }
    int n = static_cast<int>(rows.size());
    if (n < 2) return r;
    int k = static_cast<int>(rows[0].size());
    if (k < 2) return r;

    double grand = 0.0;
    for (auto& row : rows) for (double x : row) grand += x;
    grand /= static_cast<double>(n * k);

    std::vector<double> cond_mean(k, 0.0), subj_mean(n, 0.0);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < k; ++j) {
            cond_mean[j] += rows[i][j] / n;
            subj_mean[i] += rows[i][j] / k;
        }
    double ss_cond = 0.0, ss_subj = 0.0, ss_total = 0.0;
    for (int j = 0; j < k; ++j) ss_cond += n * (cond_mean[j] - grand) * (cond_mean[j] - grand);
    for (int i = 0; i < n; ++i) ss_subj += k * (subj_mean[i] - grand) * (subj_mean[i] - grand);
    for (auto& row : rows) for (double x : row) ss_total += (x - grand) * (x - grand);
    double ss_err = std::max(0.0, ss_total - ss_cond - ss_subj);

    r.df1 = k - 1;
    r.df2 = (k - 1) * (n - 1);
    r.n_subjects = n;
    double ms_cond = ss_cond / r.df1;
    double ms_err = ss_err / r.df2;
    if (ms_err <= 1e-300) {
        r.F = ss_cond > 0 ? kInf : 0.0;
        r.p = ss_cond > 0 ? 0.0 : 1.0;
        r.eta2_partial = ss_cond > 0 ? 1.0 : 0.0;
        return r;
    }
    r.F = ms_cond / ms_err;
    r.p = fSurvival(r.F, r.df1, r.df2);
    r.eta2_partial = ss_cond / (ss_cond + ss_err);
    return r;
}

PairResult pairVsIncumbent(const std::string& name,
                           const std::vector<double>& incumbent,
                           const std::vector<double>& challenger,
                           double alpha) {
    PairResult pr;
    pr.name = name;
    std::vector<std::vector<double>> data;
    std::vector<double> diffs;
    size_t n = std::min(incumbent.size(), challenger.size());
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(incumbent[i]) || !std::isfinite(challenger[i])) continue;
        data.push_back({incumbent[i], challenger[i]});
        diffs.push_back(challenger[i] - incumbent[i]);
    }
    pr.rm = rmAnova(data);
    if (diffs.size() >= 2) {
        double md = mean(diffs);
        double sd = std::sqrt(variance(diffs));
        int df = static_cast<int>(diffs.size()) - 1;
        double half = tCrit(alpha, df) * sd / std::sqrt(static_cast<double>(diffs.size()));
        pr.mean_diff = md;
        pr.ci_lo = md - half;
        pr.ci_hi = md + half;
        pr.ratio = std::pow(10.0, md);
        pr.ratio_lo = std::pow(10.0, pr.ci_lo);
        pr.ratio_hi = std::pow(10.0, pr.ci_hi);
    }
    pr.p_holm = pr.rm.p;
    return pr;
}

void holmBonferroni(std::vector<PairResult>& tests) {
    int m = static_cast<int>(tests.size());
    std::vector<int> idx(m);
    std::iota(idx.begin(), idx.end(), 0);
    std::sort(idx.begin(), idx.end(),
              [&](int a, int b) { return tests[a].rm.p < tests[b].rm.p; });
    double running = 0.0;
    for (int rank = 0; rank < m; ++rank) {
        int i = idx[rank];
        double adj = std::min(1.0, tests[i].rm.p * (m - rank));
        running = std::max(running, adj);          // enforce monotonicity
        tests[i].p_holm = running;
    }
}

}  // namespace stats
}  // namespace are

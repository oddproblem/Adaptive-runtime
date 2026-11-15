// unit_tests.cpp - deterministic checks of the math and parsers.
// Prints a JSON blob that tests/check_stats.py cross-checks against scipy.
#include <cmath>
#include <cstdio>
#include <iostream>

#include "algorithms.h"
#include "anova.h"
#include "decision.h"
#include "goodness.h"
#include "ingestion.h"
#include "live_capture.h"
#include "nlohmann/json.hpp"
#include "topology.h"

using namespace are;
using json = nlohmann::json;

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { ++failures; std::cerr << "FAIL: " << msg << "\n"; } \
                              else std::cerr << "ok:   " << msg << "\n"; } while (0)

int main() {
    json out;

    // ---- distributions -------------------------------------------------
    out["fsf_5.117_1_9"] = stats::fSurvival(5.117, 1, 9);
    out["fsf_3.2_3_27"] = stats::fSurvival(3.2, 3, 27);
    out["tcrit_0.05_9"] = stats::tCrit(0.05, 9);
    out["tcrit_0.05_30"] = stats::tCrit(0.05, 30);

    // ---- repeated-measures ANOVA on a fixed 10 x 3 dataset --------------
    std::vector<std::vector<double>> d = {
        {1.30, 1.10, 1.25}, {1.32, 1.12, 1.20}, {1.28, 1.15, 1.31}, {1.35, 1.09, 1.22},
        {1.31, 1.13, 1.27}, {1.29, 1.11, 1.24}, {1.36, 1.16, 1.29}, {1.33, 1.08, 1.26},
        {1.30, 1.14, 1.23}, {1.34, 1.12, 1.28}};
    RMResult rm = stats::rmAnova(d);
    out["rm3"] = {{"F", rm.F}, {"df1", rm.df1}, {"df2", rm.df2}, {"p", rm.p}, {"eta2p", rm.eta2_partial}};
    out["data"] = d;
    std::vector<double> inc, ch1, ch2;
    for (auto& r : d) { inc.push_back(r[0]); ch1.push_back(r[1]); ch2.push_back(r[2]); }
    auto p1 = stats::pairVsIncumbent("c1", inc, ch1);
    auto p2 = stats::pairVsIncumbent("c2", inc, ch2);
    std::vector<PairResult> ps{p1, p2};
    stats::holmBonferroni(ps);
    out["pair1"] = {{"F", p1.rm.F}, {"p", p1.rm.p}, {"ci", {p1.ci_lo, p1.ci_hi}}, {"mean_diff", p1.mean_diff},
                    {"eta2p", p1.rm.eta2_partial}};
    out["pair2"] = {{"F", p2.rm.F}, {"p", p2.rm.p}, {"ci", {p2.ci_lo, p2.ci_hi}}, {"mean_diff", p2.mean_diff}};
    out["holm"] = {ps[0].p_holm, ps[1].p_holm};
    CHECK(rm.df1 == 2 && rm.df2 == 18, "RM-ANOVA df = (k-1, (k-1)(n-1))");

    // ---- block validity + log transform ---------------------------------
    auto b_ok = stats::blockStats({10, 11, NAN, 12, NAN, NAN, NAN, NAN}, 8);
    auto b_bad = stats::blockStats({10, 11, NAN, NAN, NAN, NAN, NAN, NAN}, 8);
    CHECK(b_ok.valid && b_ok.recv == 3, "block with 3 replies is valid");
    CHECK(!b_bad.valid, "block with 2 replies is discarded");
    CHECK(std::fabs(b_ok.mean_log - (std::log10(10) + std::log10(11) + std::log10(12)) / 3) < 1e-12,
          "block mean is mean of log10(RTT)");

    // ---- tshark parser ---------------------------------------------------
    PacketMetadata pm;
    CHECK(parseTsharkLine("1794596003.383603278\t10.0.0.2\t10.0.0.1\t62\t0.010399853\t74", pm)
          && pm.estimated_hops == 2 && std::fabs(pm.ack_rtt_ms - 10.399853) < 1e-6,
          "ACK line: hops=64-62=2, ack_rtt in ms");
    CHECK(parseTsharkLine("1794596003.37\t10.0.0.1\t10.0.0.2\t64\t\t74", pm) && std::isnan(pm.ack_rtt_ms),
          "empty ack_rtt -> NaN, no crash");
    CHECK(!parseTsharkLine("1794596001.499816417\t\t\t\t\t70", pm), "non-IP frame rejected");
    CHECK(nearestTTLCeiling(120) == 128 && nearestTTLCeiling(250) == 255, "TTL ceilings 64/128/255");

    // ---- path algorithms on a diamond with a narrow fast branch ---------
    //   s1-s2-s4 : 2+2 ms, 5 Mb/s   (Dijkstra on delay)
    //   s1-s3-s4 : 6+6 ms, 100 Mb/s (J(P) with bottleneck bandwidth)
    Topology t;
    t.load(R"({"nodes":["s1","s2","s3","s4","h1","h2"],
      "hosts":{"h1":{"ip":"10.0.0.1","mac":"a","switch":"s1"},"h2":{"ip":"10.0.0.2","mac":"b","switch":"s4"}},
      "links":[{"a":"h1","b":"s1","port_a":0,"port_b":1,"cfg":{"bw":100}},
               {"a":"h2","b":"s4","port_a":0,"port_b":1,"cfg":{"bw":100}},
               {"a":"s1","b":"s2","port_a":2,"port_b":1,"cfg":{"bw":5}},
               {"a":"s2","b":"s4","port_a":2,"port_b":2,"cfg":{"bw":5}},
               {"a":"s1","b":"s3","port_a":3,"port_b":1,"cfg":{"bw":100}},
               {"a":"s3","b":"s4","port_a":2,"port_b":3,"cfg":{"bw":100}}]})");
    for (auto* l : t.links()) {
        bool fast = (l->a == "s2" || l->b == "s2");
        l->delay_ms = l->base_delay_ms = fast ? 2.0 : 6.0;
        l->loss = 0; l->util = 0; l->w_link = fast ? 3.0 : 5.0;
    }
    Normalization n;
    n.delay_ms = {32, 27}; n.loss = {0.11, 0.17}; n.inv_bw = {0.05, 0.05}; n.hops = {2.9, 1.2};
    n.bandwidth_mbps = {46, 33}; n.throughput_mbps = {39, 27}; n.latency_ms = {32, 27};
    PathEvaluator ev(n, CostWeights{}, GoodnessWeights{});
    Router rt(t, ev);
    auto dj = rt.dijkstra("s1", "s4"), as = rt.astar("s1", "s4"), ac = rt.aco("s1", "s4"), ga = rt.ga("s1", "s4");
    out["paths"] = {{"Dijkstra", dj.path}, {"A*", as.path}, {"ACO", ac.path}, {"GA", ga.path}};
    CHECK(pathStr(dj.path) == "s1-s2-s4", "Dijkstra takes the lowest static delay path");
    CHECK(pathStr(as.path) == "s1-s2-s4", "A* follows lowest additive W_link");
    CHECK(pathStr(ac.path) == "s1-s3-s4", "ACO picks the wide path under J(P) (bottleneck term)");
    CHECK(pathStr(ga.path) == "s1-s3-s4", "GA picks the wide path under J(P)");
    auto pmA = pathMetrics(t, dj.path), pmB = pathMetrics(t, ac.path);
    CHECK(std::fabs(pmA.bottleneck_bw - 5.0) < 1e-9, "bottleneck = min over links");
    // throughput = bandwidth * efficiency
    t.link("s1", "s3")->loss = 0.1; t.link("s3", "s4")->loss = 0.1;
    auto pmL = pathMetrics(t, ac.path);
    CHECK(std::fabs(pmL.efficiency - 0.81) < 1e-9 && std::fabs(pmL.throughput - 100 * 0.81) < 1e-9,
          "throughput = bottleneck bandwidth * efficiency (prod(1-loss))");
    double g = ev.goodness(2, 100, 20, 0.9);
    double g_exp = -0.5 * (2 - 2.9) / 1.2 + 1.0 * (100 - 46) / 33.0 - 1.0 * (20 - 32) / 27.0 + 1.0 * (90 - 39) / 27.0;
    CHECK(std::fabs(g - g_exp) < 1e-9, "Goodness = Wh*z(hops)+Wbw*z(bw)+Wlat*z(lat)+Wtp*z(bw*eff)");
    (void)pmB;

    // ---- live capture: IPv6 addresses are compared as binary, not as text ----
    CHECK(canonIp("2001:DB8:0:0:0:0:0:1") == "2001:db8::1", "IPv6 canonical form (case, zero runs)");
    CHECK(canonIp("0:0:0:0:0:0:0:1") == canonIp("::1"), "::1 equals its expanded form");
    CHECK(canonIp("10.0.0.001") == "10.0.0.001" || canonIp("10.0.0.1") == "10.0.0.1", "IPv4 stays valid");
    {
        std::vector<std::string> f(kLiveTsharkFields.size());
        f[0] = "1700000000.5"; f[5] = "120";
        f[6] = "2001:DB8:0:0:0:0:0:5"; f[7] = "2001:4860:4860:0:0:0:0:8888"; f[8] = "64";
        f[9] = "eth:ethertype:ipv6:udp:quic"; f[12] = "5000"; f[13] = "443";
        std::string line;
        for (size_t i = 0; i < f.size(); ++i) line += (i ? "\t" : "") + f[i];
        LivePacket lp;
        bool ok = parseLiveLine(line, lp);
        CHECK(ok && lp.family == 6 && lp.src == "2001:db8::5" && lp.dst == "2001:4860:4860::8888" && lp.udp,
              "live tshark line with IPv6 addresses parses to canonical addresses");
    }

    // ---- decision layer ---------------------------------------------------
    double wl, wh;
    wilson(126, 400, 1.959963984540054, wl, wh);
    out["wilson_126_400"] = {wl, wh};
    DecisionLayer dl(DecisionConfig{});
    ArmOutcome clean{400, 400, 20.0}, lossy{400, 274, 8.7};
    // faster but lossy incumbent vs slower clean challenger: repair, swap
    auto c1 = dl.score(0.99, 0.34, 0.40, 6.0, 1e-10, lossy, clean);
    CHECK(c1.constraint == "repair" && c1.passes, "loss-violating incumbent is repaired despite latency");
    // idle: challenger slower, both clean: latency CI vetoes
    auto c2 = dl.score(0.99, 0.21, 0.25, 6.0, 1e-10, clean, clean);
    CHECK(!c2.passes && c2.s_ci == -1.0, "slower challenger on a clean network is rejected");
    // lossy challenger can never win
    auto c3 = dl.score(0.99, -0.4, -0.3, 6.0, 1e-10, clean, lossy);
    CHECK(c3.constraint == "violates" && !c3.passes, "loss-violating challenger is rejected");
    // equal latency (CI straddles 0, ANOVA not significant), differing loss
    ArmOutcome same_rtt_clean{400, 400, 20.0}, same_rtt_lossy{400, 340, 20.0};
    auto e1 = dl.score(0.01, -0.01, 0.01, 0.5, 0.7, same_rtt_lossy, same_rtt_clean);
    CHECK(e1.constraint == "repair" && e1.significant && e1.passes,
          "equal latency: a lossy incumbent is abandoned for a clean challenger");
    auto e2 = dl.score(0.01, -0.01, 0.01, 0.5, 0.7, same_rtt_clean, same_rtt_clean);
    CHECK(!e2.passes && !e2.significant, "equal latency, both clean: no swap");
    auto e3 = dl.score(0.01, -0.01, 0.01, 0.5, 0.7, same_rtt_clean, same_rtt_lossy);
    CHECK(e3.constraint == "violates" && !e3.passes, "equal latency: a lossy challenger is rejected");
    // equal latency, challenger has much less bandwidth and both are clean: stays
    auto e4 = dl.score(0.01, -0.01, 0.01, -4.0, 0.7, same_rtt_clean, same_rtt_clean);
    CHECK(!e4.passes, "equal latency, lower bandwidth challenger: no swap");
    // p alone is not enough
    auto c4 = dl.score(0.02, -0.001, 0.001, 0.0, 1e-6, clean, clean);
    CHECK(!c4.passes, "significant p with negligible effect does not swap");

    std::cout << out.dump() << std::endl;
    std::cerr << (failures ? "UNIT TESTS FAILED: " : "UNIT TESTS PASSED, failures=") << failures << "\n";
    return failures ? 1 : 0;
}

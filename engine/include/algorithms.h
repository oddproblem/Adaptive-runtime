// algorithms.h - path computation on the measured switch graph.
//
//   Dijkstra : the baseline "default protocol". Single additive cost = the
//              link delays measured at start-up (static costs, like OSPF).
//              It is exactly optimal for that cost and does NOT react to load.
//   A*       : additive cost = live ML link weight W_link (XGBoost), with the
//              admissible heuristic  hopDistance(n, dst) * min(W_link).
//   ACO      : ants walk the graph guided by pheromone and 1/W_link, and are
//              scored with the multi-constraint, non-additive J(P).
//   GA       : population of loop-free paths evolved under fitness J(P).
//
// ACO and GA optimise J(P) directly (bottleneck bandwidth is a min, loss is a
// product), which a single-additive shortest-path search cannot represent.
#pragma once

#include <random>
#include <set>
#include <string>

#include "common.h"
#include "goodness.h"
#include "topology.h"

namespace are {

struct AlgoResult {
    explicit AlgoResult(Algo a = Algo::Dijkstra) : algo(a) {}
    Algo algo;
    Path path;
    double objective = kInf;   // the algorithm's own objective value
    double J = kInf;           // J(P) for comparison across algorithms
    double runtime_ms = 0.0;
};

class Router {
public:
    Router(const Topology& topo, const PathEvaluator& eval, unsigned seed = 7)
        : topo_(topo), eval_(eval), rng_(seed) {}

    AlgoResult dijkstra(const std::string& src, const std::string& dst);
    AlgoResult astar(const std::string& src, const std::string& dst);
    AlgoResult aco(const std::string& src, const std::string& dst,
                   int ants = 24, int iters = 30);
    AlgoResult ga(const std::string& src, const std::string& dst,
                  int pop = 30, int gens = 40);
    AlgoResult run(Algo a, const std::string& src, const std::string& dst);

private:
    template <class W>
    Path shortest(const std::string& src, const std::string& dst, W weight,
                  bool use_heuristic, double* cost);
    Path randomWalk(const std::string& src, const std::string& dst,
                    const std::set<std::string>* ok = nullptr);
    std::set<std::string> canReach(const std::string& dst) const;
    const Topology& topo_;
    const PathEvaluator& eval_;
    std::mt19937 rng_;
};

}  // namespace are

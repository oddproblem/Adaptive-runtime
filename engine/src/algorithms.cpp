// algorithms.cpp
#include "algorithms.h"

#include <algorithm>
#include <map>
#include <queue>
#include <set>

namespace are {

namespace {
double nz(double x, double fallback) { return std::isfinite(x) ? x : fallback; }
double elapsedMs(double t0) { return (now_s() - t0) * 1000.0; }
bool loopFree(const Path& p) { return std::set<std::string>(p.begin(), p.end()).size() == p.size(); }
}  // namespace

template <class W>
Path Router::shortest(const std::string& src, const std::string& dst, W weight,
                      bool use_heuristic, double* cost) {
    double min_w = kInf;
    if (use_heuristic) {
        for (auto* l : const_cast<Topology&>(topo_).links())
            min_w = std::min(min_w, weight(*l));
        if (!std::isfinite(min_w)) min_w = 0.0;
    }
    auto h = [&](const std::string& n) {
        return use_heuristic ? topo_.hopDistance(n, dst) * min_w : 0.0;
    };
    using QE = std::pair<double, std::string>;
    std::priority_queue<QE, std::vector<QE>, std::greater<QE>> pq;
    std::map<std::string, double> g{{src, 0.0}};
    std::map<std::string, std::string> prev;
    std::set<std::string> closed;
    pq.push({h(src), src});
    while (!pq.empty()) {
        auto [f, u] = pq.top(); pq.pop();
        if (closed.count(u)) continue;
        closed.insert(u);
        if (u == dst) break;
        for (auto& v : topo_.neighbours(u)) {
            if (closed.count(v)) continue;
            double nd = g[u] + weight(*topo_.link(u, v));
            if (!g.count(v) || nd < g[v]) {
                g[v] = nd; prev[v] = u;
                pq.push({nd + h(v), v});
            }
        }
    }
    if (!g.count(dst)) { if (cost) *cost = kInf; return {}; }
    Path p{dst};
    while (p.back() != src) p.push_back(prev[p.back()]);
    std::reverse(p.begin(), p.end());
    if (cost) *cost = g[dst];
    return p;
}

AlgoResult Router::dijkstra(const std::string& src, const std::string& dst) {
    double t0 = now_s();
    AlgoResult r(Algo::Dijkstra);
    r.path = shortest(src, dst, [](const LinkState& l) {
        return std::max(0.01, nz(l.base_delay_ms, 1.0)); }, false, &r.objective);
    r.J = eval_.J(topo_, r.path);
    r.runtime_ms = elapsedMs(t0);
    return r;
}

AlgoResult Router::astar(const std::string& src, const std::string& dst) {
    double t0 = now_s();
    AlgoResult r(Algo::AStar);
    r.path = shortest(src, dst, [](const LinkState& l) {
        return std::max(0.01, nz(l.w_link, 50.0)); }, true, &r.objective);
    r.J = eval_.J(topo_, r.path);
    r.runtime_ms = elapsedMs(t0);
    return r;
}

// Nodes from which dst is reachable. On the undirected Mininet graph this is
// every node (so nothing changes there); on the directed live graph it keeps
// ants and random walks out of branches that lead elsewhere.
std::set<std::string> Router::canReach(const std::string& dst) const {
    std::set<std::string> ok;
    for (auto& n : topo_.switches())
        if (topo_.hopDistance(n, dst) < (1 << 20)) ok.insert(n);
    return ok;
}

Path Router::randomWalk(const std::string& src, const std::string& dst, const std::set<std::string>* ok) {
    Path p{src};
    std::set<std::string> seen{src};
    while (p.back() != dst) {
        std::vector<std::string> opts;
        for (auto& v : topo_.neighbours(p.back()))
            if (!seen.count(v) && (!ok || ok->count(v))) opts.push_back(v);
        if (opts.empty()) return {};
        std::uniform_int_distribution<size_t> d(0, opts.size() - 1);
        auto v = opts[d(rng_)];
        p.push_back(v); seen.insert(v);
    }
    return p;
}

AlgoResult Router::aco(const std::string& src, const std::string& dst, int ants, int iters) {
    double t0 = now_s();
    AlgoResult r(Algo::ACO);
    const double alpha = 1.0, beta = 2.0, rho = 0.3, Q = 1.0;
    std::map<std::pair<std::string, std::string>, double> tau;
    auto T = [&](const std::string& a, const std::string& b) -> double& {
        auto k = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
        auto it = tau.find(k);
        if (it == tau.end()) it = tau.emplace(k, 1.0).first;
        return it->second;
    };
    std::uniform_real_distribution<double> U(0.0, 1.0);
    const std::set<std::string> reach = canReach(dst);
    Path best; double bestJ = kInf;
    for (int it = 0; it < iters; ++it) {
        std::vector<std::pair<Path, double>> tours;
        for (int a = 0; a < ants; ++a) {
            Path p{src};
            std::set<std::string> seen{src};
            bool ok = true;
            while (p.back() != dst) {
                std::vector<std::string> opts; std::vector<double> w;
                for (auto& v : topo_.neighbours(p.back())) {
                    if (seen.count(v) || !reach.count(v)) continue;
                    double eta = 1.0 / std::max(0.01, nz(topo_.link(p.back(), v)->w_link, 50.0));
                    opts.push_back(v);
                    w.push_back(std::pow(T(p.back(), v), alpha) * std::pow(eta, beta));
                }
                if (opts.empty()) { ok = false; break; }
                double s = 0; for (double x : w) s += x;
                double pick = U(rng_) * s; size_t k = 0;
                for (; k + 1 < w.size() && pick > w[k]; ++k) pick -= w[k];
                p.push_back(opts[k]); seen.insert(opts[k]);
            }
            if (!ok) continue;
            double j = eval_.J(topo_, p);
            tours.push_back({p, j});
            if (j < bestJ) { bestJ = j; best = p; }
        }
        for (auto& [k, v] : tau) v *= (1.0 - rho);          // evaporation
        for (auto& [p, j] : tours) {
            // J is a z-score sum and can be negative: deposit by rank-safe transform
            double dep = Q / (1.0 + std::exp(j));
            for (size_t i = 0; i + 1 < p.size(); ++i) T(p[i], p[i + 1]) += dep;
        }
    }
    r.path = best; r.objective = bestJ; r.J = bestJ;
    r.runtime_ms = elapsedMs(t0);
    return r;
}

AlgoResult Router::ga(const std::string& src, const std::string& dst, int pop, int gens) {
    double t0 = now_s();
    AlgoResult r(Algo::GA);
    const std::set<std::string> reach = canReach(dst);
    std::vector<Path> P;
    for (int i = 0; i < pop * 4 && static_cast<int>(P.size()) < pop; ++i) {
        Path p = randomWalk(src, dst, &reach);
        if (!p.empty()) P.push_back(p);
    }
    if (P.empty()) { r.runtime_ms = elapsedMs(t0); return r; }
    auto fit = [&](const Path& p) { return eval_.J(topo_, p); };
    std::uniform_real_distribution<double> U(0.0, 1.0);
    auto tournament = [&]() -> const Path& {
        std::uniform_int_distribution<size_t> d(0, P.size() - 1);
        const Path* best = &P[d(rng_)];
        for (int k = 0; k < 2; ++k) { const Path& c = P[d(rng_)]; if (fit(c) < fit(*best)) best = &c; }
        return *best;
    };
    for (int g = 0; g < gens; ++g) {
        std::sort(P.begin(), P.end(), [&](const Path& a, const Path& b) { return fit(a) < fit(b); });
        std::vector<Path> next(P.begin(), P.begin() + std::min<size_t>(2, P.size()));  // elitism
        while (static_cast<int>(next.size()) < pop) {
            Path a = tournament(), b = tournament(), child = a;
            // crossover at a shared intermediate node
            std::vector<std::string> common;
            for (size_t i = 1; i + 1 < a.size(); ++i)
                if (std::find(b.begin(), b.end(), a[i]) != b.end()) common.push_back(a[i]);
            if (!common.empty()) {
                std::uniform_int_distribution<size_t> d(0, common.size() - 1);
                auto n = common[d(rng_)];
                auto ia = std::find(a.begin(), a.end(), n), ib = std::find(b.begin(), b.end(), n);
                child.assign(a.begin(), ia);
                child.insert(child.end(), ib, b.end());
            }
            // mutation: re-route the tail from a random node
            if (U(rng_) < 0.3 && child.size() > 2) {
                std::uniform_int_distribution<size_t> d(1, child.size() - 2);
                size_t cut = d(rng_);
                Path tail = randomWalk(child[cut], dst, &reach);
                if (!tail.empty()) { child.resize(cut); child.insert(child.end(), tail.begin(), tail.end()); }
            }
            if (loopFree(child) && std::isfinite(fit(child))) next.push_back(child);
            else next.push_back(a);
        }
        P.swap(next);
    }
    auto best = *std::min_element(P.begin(), P.end(),
                                  [&](const Path& a, const Path& b) { return fit(a) < fit(b); });
    r.path = best; r.objective = fit(best); r.J = r.objective;
    r.runtime_ms = elapsedMs(t0);
    return r;
}

AlgoResult Router::run(Algo a, const std::string& src, const std::string& dst) {
    switch (a) {
        case Algo::Dijkstra: return dijkstra(src, dst);
        case Algo::AStar:    return astar(src, dst);
        case Algo::ACO:      return aco(src, dst);
        case Algo::GA:       return ga(src, dst);
    }
    return AlgoResult(a);
}

}  // namespace are

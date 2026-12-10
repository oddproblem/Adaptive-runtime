// concurrency_test.cpp - hammers the shared Topology from several threads the
// way the engine does at run time, so ThreadSanitizer can see every access:
//   * 2 "telemetry" writers update delay/loss/util under topo.mtx()
//   * 1 "ML" thread runs linkFeatureSnapshot() -> fake predict -> applyLinkWeights()
//     (the exact sequence LinkTelemetry::sweep() uses, with the lock taken inside)
//   * 3 "decision" readers run all four routing algorithms and pathMetrics()
//     under topo.mtx(), as Engine::tournament() does
//
// Build and run under TSan (see .github/workflows/ci.yml):
//   g++ -std=c++17 -g -O1 -fsanitize=thread ... tests/concurrency_test.cpp ... && ./concurrency_test
// `./concurrency_test --unsafe` makes one reader skip the lock: a negative
// control that TSan must flag (it is not run in CI).
#include <atomic>
#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>
#include <vector>

#include "algorithms.h"
#include "goodness.h"
#include "topology.h"

using namespace are;

int main(int argc, char** argv) {
    const bool unsafe = argc > 1 && std::strcmp(argv[1], "--unsafe") == 0;
    const int iters = 400;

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
        l->delay_ms = l->base_delay_ms = 2.0;
        l->loss = 0; l->util = 0; l->w_link = 1.0;
    }
    Normalization n;
    n.delay_ms = {32, 27}; n.loss = {0.11, 0.17}; n.inv_bw = {0.05, 0.05}; n.hops = {2.9, 1.2};
    n.bandwidth_mbps = {46, 33}; n.throughput_mbps = {39, 27}; n.latency_ms = {32, 27};
    PathEvaluator ev(n, CostWeights{}, GoodnessWeights{});

    std::atomic<int> bad_paths{0}, bad_weights{0}, size_mismatch{0};
    std::vector<std::thread> th;

    for (int w = 0; w < 2; ++w)
        th.emplace_back([&, w] {
            for (int i = 0; i < iters; ++i) {
                std::lock_guard<std::mutex> lk(t.mtx());
                for (auto* l : t.links()) {
                    l->delay_ms = 1.0 + ((i + w) % 7);
                    l->loss = ((i * 3 + w) % 5) * 0.01;
                    l->util = ((i + 2 * w) % 9) / 10.0;
                    l->samples += 1;
                }
            }
        });

    th.emplace_back([&] {
        for (int i = 0; i < iters; ++i) {
            auto rows = t.linkFeatureSnapshot();
            std::vector<double> w;
            for (auto& r : rows) w.push_back(r[0] + 10.0 * r[1] + r[2]);   // stand-in for XGBoost
            if (!t.applyLinkWeights(w)) ++size_mismatch;
        }
    });

    for (int r = 0; r < 3; ++r)
        th.emplace_back([&, r] {
            Router rt(t, ev);
            for (int i = 0; i < iters / 4; ++i) {
                if (unsafe && r == 0) {          // negative control: read without the lock
                    volatile double d = 0;
                    for (auto* l : t.links()) d = d + l->delay_ms + l->w_link;
                    continue;
                }
                std::lock_guard<std::mutex> lk(t.mtx());
                for (Algo a : {Algo::Dijkstra, Algo::AStar, Algo::ACO, Algo::GA}) {
                    auto res = rt.run(a, "s1", "s4");
                    if (res.path.size() < 3 || res.path.front() != "s1" || res.path.back() != "s4") ++bad_paths;
                    auto pm = pathMetrics(t, res.path);
                    if (!pm.valid) ++bad_paths;
                }
                for (auto* l : t.links())
                    if (!std::isfinite(l->w_link)) ++bad_weights;
            }
        });

    for (auto& x : th) x.join();

    int fails = bad_paths + bad_weights + size_mismatch;
    std::cerr << "concurrency: bad_paths=" << bad_paths << " bad_weights=" << bad_weights
              << " size_mismatch=" << size_mismatch << "\n";
    std::cerr << (fails ? "CONCURRENCY TEST FAILED" : "CONCURRENCY TEST PASSED") << "\n";
    return fails ? 1 : 0;
}

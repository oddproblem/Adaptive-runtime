// main.cpp - 6G Adaptive ML Routing Engine (V3, Linux / Mininet).
//   routing_engine <config.json> [--duration S] [--results DIR]
#include <csignal>
#include <iostream>
#include <string>

#include "engine.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <config.json> [--duration S] [--results DIR]\n";
        return 1;
    }
    std::signal(SIGPIPE, SIG_IGN);
    // graceful stop: finish the current probe frame, write final status, exit
    auto onStop = [](int) { are::g_stop_requested = true; };
    std::signal(SIGINT, onStop);
    std::signal(SIGTERM, onStop);
    try {
        auto cfg = are::EngineConfig::load(argv[1]);
        for (int i = 2; i + 1 < argc; i += 2) {
            std::string k = argv[i];
            if (k == "--duration") cfg.duration_s = std::stod(argv[i + 1]);
            else if (k == "--results") cfg.results_dir = argv[i + 1];
        }
        are::Engine e(cfg);
        return e.run();
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << "\n";
        return 2;
    }
}

// live_main.cpp - live mode on the PC's real network (see live_engine.h).
//   live_engine <config.json> --results DIR --local IP[,IP...] [--duration S]
//               [--iface NAME] [--access-mbps N] [--fifo PATH] [--python PATH]
#include <csignal>
#include <iostream>
#include <sstream>
#include <string>

#include "live_engine.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <live.json> --results DIR --local IP[,IP] [--duration S]"
                     " [--iface NAME] [--access-mbps N] [--fifo PATH] [--python PATH]\n";
        return 1;
    }
    if (std::string(argv[1]) == "--tshark-fields") {     // used by run_live.ps1
        for (auto& f : are::kLiveTsharkFields) std::cout << "-e " << f << " ";
        std::cout << "\n";
        return 0;
    }
    std::signal(SIGPIPE, SIG_IGN);
    auto onStop = [](int) { are::g_stop_requested = true; };
    std::signal(SIGINT, onStop);
    std::signal(SIGTERM, onStop);
    try {
        auto cfg = are::LiveConfig::load(argv[1]);
        for (int i = 2; i + 1 < argc; i += 2) {
            std::string k = argv[i], v = argv[i + 1];
            if (k == "--duration") cfg.duration_s = std::stod(v);
            else if (k == "--results") cfg.results_dir = v;
            else if (k == "--iface") cfg.iface = v;
            else if (k == "--access-mbps") cfg.access_mbps = std::stod(v);
            else if (k == "--fifo") cfg.fifo = v;
            else if (k == "--python") cfg.python = v;
            else if (k == "--local") {
                std::stringstream ss(v);
                std::string ip;
                while (std::getline(ss, ip, ',')) if (!ip.empty()) cfg.local_ips.push_back(ip);
            }
        }
        if (cfg.local_ips.empty()) { std::cerr << "--local is required\n"; return 1; }
        are::LiveEngine e(cfg);
        return e.run();
    } catch (const std::exception& e) {
        std::cerr << "fatal: " << e.what() << "\n";
        return 2;
    }
}

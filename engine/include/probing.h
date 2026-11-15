// probing.h - active probing engine (spec 4) with shadow routing (spec 1).
//
// For each arm (incumbent + challengers with a distinct path):
//   frame  = 5 blocks, block = 8 ICMP echoes  -> 40 probes per frame
//   10 frames per arm (400 probes per arm), temporally interleaved:
//   round r: arms in rotated order (D,C1,C2 / C1,C2,D / ...), each frame
//   preceded by installing that arm's ICMP-only steering rules.
// A block counts only if >= 3 echoes returned (enforced in stats::blockStats).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "anova.h"
#include "common.h"
#include "icmp_prober.h"
#include "sdn.h"

namespace are {

struct Arm {
    Arm() = default;
    Arm(std::string l, std::vector<Algo> a, Path p, bool inc)
        : label(std::move(l)), algos(std::move(a)), path(std::move(p)), incumbent(inc) {}
    std::string label;             // "Dijkstra" or "A*+ACO" when paths coincide
    std::vector<Algo> algos;
    Path path;
    bool incumbent = false;
    // results
    std::vector<FrameStats> frames;    // index = round
    int sent = 0, recv = 0;
    double mean_rtt_ms = kNaN;
    int ttl_hops = -1;                 // estimated_hops seen by tshark during this arm
};

struct ProbeConfig {
    int frames = 10, blocks = 5, pings = 8;
    int ping_interval_ms = 20, block_tail_ms = 400, settle_ms = 60;
};

class ProbeCampaign {
public:
    ProbeCampaign(SdnController& sdn, IcmpProber& prober, const Host& src, const Host& dst,
                  ProbeConfig cfg)
        : sdn_(sdn), prober_(prober), src_(src), dst_(dst), cfg_(cfg) {}

    // Progress hook, called before (done=false) and after (done=true) every
    // frame with the round and arm index. Returning false aborts the campaign.
    using Progress = std::function<bool(int round, int arm, bool done)>;

    // Runs the full interleaved campaign; fills arm.frames etc.
    // Returns false if `progress` asked to abort.
    bool run(std::vector<Arm>& arms, const std::function<void(const std::string&)>& log,
             const Progress& progress = nullptr);
    // non-empty when run() returned false because of an SDN failure (not a stop request)
    const std::string& error() const { return error_; }

private:
    std::string error_;
    SdnController& sdn_;
    IcmpProber& prober_;
    const Host& src_;
    const Host& dst_;
    ProbeConfig cfg_;
};

}  // namespace are

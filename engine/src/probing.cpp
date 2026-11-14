// probing.cpp
#include "probing.h"

#include <cmath>
#include <functional>
#include <sstream>
#include <thread>

namespace are {

bool ProbeCampaign::run(std::vector<Arm>& arms, const std::function<void(const std::string&)>& log,
                        const Progress& progress) {
    const int A = static_cast<int>(arms.size());
    for (auto& a : arms) { a.frames.assign(cfg_.frames, FrameStats{}); a.sent = a.recv = 0; }
    std::vector<double> rtt_sum(A, 0.0);

    for (int r = 0; r < cfg_.frames; ++r) {
        for (int k = 0; k < A; ++k) {
            int ai = (r + k) % A;                      // rotate order each round
            Arm& arm = arms[ai];
            if (progress && !progress(r, ai, false)) return false;
            uint64_t cookie = 0x40 + static_cast<uint64_t>(ai);
            sdn_.installPairPath(cookie, 200, src_, dst_, arm.path, /*icmp_only=*/true);
            std::this_thread::sleep_for(std::chrono::milliseconds(cfg_.settle_ms));

            std::vector<BlockStats> blocks;
            for (int b = 0; b < cfg_.blocks; ++b) {
                auto rtts = prober_.burst(dst_.ip, cfg_.pings, cfg_.ping_interval_ms, cfg_.block_tail_ms);
                BlockStats bs = stats::blockStats(rtts, cfg_.pings);
                arm.sent += cfg_.pings;
                arm.recv += bs.recv;
                for (double x : rtts) if (std::isfinite(x)) rtt_sum[ai] += x;
                blocks.push_back(bs);
            }
            if (prober_.lastReplyTtl() > 0)
                arm.ttl_hops = 64 - prober_.lastReplyTtl();   // switches decrement TTL
            arm.frames[r] = stats::frameStats(blocks, r);
            sdn_.deleteCookie(cookie);                 // back to user routing

            std::ostringstream os;
            os << "  round " << (r + 1) << " " << arm.label << " [" << pathStr(arm.path) << "] "
               << "valid_blocks=" << arm.frames[r].valid_blocks << "/" << cfg_.blocks
               << " frame_log10=" << arm.frames[r].value
               << " (~" << std::pow(10.0, arm.frames[r].value) << " ms)";
            log(os.str());
            if (progress && !progress(r, ai, true)) return false;
        }
    }
    for (int i = 0; i < A; ++i)
        arms[i].mean_rtt_ms = arms[i].recv ? rtt_sum[i] / arms[i].recv : kNaN;
    return true;
}

}  // namespace are

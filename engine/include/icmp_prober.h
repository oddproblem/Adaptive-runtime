// icmp_prober.h - real ICMP Echo generator running inside a Mininet host.
//
// A raw ICMP socket is created inside the network namespace of a Mininet host
// (setns on /proc/<pid>/ns/net from a short-lived helper thread). The socket
// stays bound to that namespace, so the engine - running in the root
// namespace - emits genuine echo requests that leave the host's own interface
// and cross the emulated switches. Needs root (CAP_NET_RAW, CAP_SYS_ADMIN).
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace are {

class IcmpProber {
public:
    explicit IcmpProber(int netns_pid, uint16_t ident);
    ~IcmpProber();
    IcmpProber(const IcmpProber&) = delete;
    IcmpProber& operator=(const IcmpProber&) = delete;

    // Send `count` echo requests to dst_ip spaced `interval_ms` apart, then keep
    // listening until `tail_ms` after the last send. Returns one entry per probe:
    // RTT in ms, or NaN if no reply arrived.
    std::vector<double> burst(const std::string& dst_ip, int count,
                              int interval_ms, int tail_ms);
    // IP TTL of the most recent echo reply (-1 if none) -> hop count check
    int lastReplyTtl() const { return last_ttl_; }

private:
    int last_ttl_ = -1;
    int fd_ = -1;
    uint16_t ident_;
    uint16_t seq_ = 0;
    std::mutex mtx_;
};

}  // namespace are

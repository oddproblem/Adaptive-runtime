// icmp_prober.cpp
#include "icmp_prober.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/ip.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <stdexcept>
#include <thread>

#include "common.h"

namespace are {

namespace {

uint16_t checksum(const void* data, size_t len) {
    const uint16_t* p = static_cast<const uint16_t*>(data);
    uint32_t sum = 0;
    for (; len > 1; len -= 2) sum += *p++;
    if (len) sum += *reinterpret_cast<const uint8_t*>(p);
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Create a raw ICMP socket inside the netns of `pid`.
int socketInNetns(int pid) {
    int result = -1;
    std::string err;
    std::thread t([&] {
        std::string ns = "/proc/" + std::to_string(pid) + "/ns/net";
        int nsfd = open(ns.c_str(), O_RDONLY | O_CLOEXEC);
        if (nsfd < 0) { err = "open " + ns + ": " + strerror(errno); return; }
        if (setns(nsfd, CLONE_NEWNET) != 0) { err = std::string("setns: ") + strerror(errno); close(nsfd); return; }
        close(nsfd);
        result = socket(AF_INET, SOCK_RAW | SOCK_CLOEXEC, IPPROTO_ICMP);
        if (result < 0) err = std::string("socket: ") + strerror(errno);
    });
    t.join();   // thread ends inside the netns; the socket keeps that netns
    if (result < 0) throw std::runtime_error("IcmpProber: " + err);
    return result;
}

#pragma pack(push, 1)
struct EchoPacket {
    icmphdr hdr;
    int64_t t_ns;
    char pad[48];
};
#pragma pack(pop)

}  // namespace

IcmpProber::IcmpProber(int netns_pid, uint16_t ident) : ident_(ident) {
    fd_ = socketInNetns(netns_pid);
}

IcmpProber::~IcmpProber() {
    if (fd_ >= 0) close(fd_);
}

std::vector<double> IcmpProber::burst(const std::string& dst_ip, int count,
                                      int interval_ms, int tail_ms) {
    std::lock_guard<std::mutex> lk(mtx_);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    if (inet_pton(AF_INET, dst_ip.c_str(), &dst.sin_addr) != 1)
        throw std::runtime_error("bad ip " + dst_ip);

    // drain anything stale in the socket buffer
    char rb[1500];
    while (recv(fd_, rb, sizeof(rb), MSG_DONTWAIT) > 0) {}

    std::vector<double> rtt(count, kNaN);
    std::vector<uint16_t> seqs(count);
    std::vector<int64_t> sent_at(count, 0);
    int received = 0;

    auto handle = [&](int64_t deadline_ns) {
        while (received < count) {
            int64_t left = deadline_ns - nowNs();
            if (left <= 0) return;
            pollfd pfd{fd_, POLLIN, 0};
            int pr = poll(&pfd, 1, static_cast<int>(left / 1000000) + 1);
            if (pr <= 0) return;
            sockaddr_in from{};
            socklen_t fl = sizeof(from);
            ssize_t n = recvfrom(fd_, rb, sizeof(rb), 0, reinterpret_cast<sockaddr*>(&from), &fl);
            int64_t t = nowNs();
            if (n <= 0) continue;
            auto* ip = reinterpret_cast<iphdr*>(rb);
            size_t ihl = static_cast<size_t>(ip->ihl) * 4;
            if (static_cast<size_t>(n) < ihl + sizeof(icmphdr)) continue;
            auto* ic = reinterpret_cast<icmphdr*>(rb + ihl);
            if (ic->type != ICMP_ECHOREPLY || ntohs(ic->un.echo.id) != ident_) continue;
            if (from.sin_addr.s_addr != dst.sin_addr.s_addr) continue;
            last_ttl_ = ip->ttl;
            uint16_t s = ntohs(ic->un.echo.sequence);
            for (int i = 0; i < count; ++i) {
                if (seqs[i] == s && sent_at[i] && std::isnan(rtt[i])) {
                    rtt[i] = (t - sent_at[i]) / 1e6;
                    ++received;
                    break;
                }
            }
        }
    };

    for (int i = 0; i < count; ++i) {
        EchoPacket pkt{};
        pkt.hdr.type = ICMP_ECHO;
        pkt.hdr.code = 0;
        pkt.hdr.un.echo.id = htons(ident_);
        seqs[i] = ++seq_;
        pkt.hdr.un.echo.sequence = htons(seqs[i]);
        pkt.t_ns = nowNs();
        pkt.hdr.checksum = 0;
        pkt.hdr.checksum = checksum(&pkt, sizeof(pkt));
        sent_at[i] = nowNs();
        sendto(fd_, &pkt, sizeof(pkt), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        handle(nowNs() + static_cast<int64_t>(interval_ms) * 1000000);
    }
    handle(nowNs() + static_cast<int64_t>(tail_ms) * 1000000);
    return rtt;
}

}  // namespace are

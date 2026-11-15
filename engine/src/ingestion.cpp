// ingestion.cpp
#include "ingestion.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>
#include <sstream>
#include <vector>

#include "common.h"

namespace are {

int nearestTTLCeiling(int ttl) {
    if (ttl <= 64) return 64;
    if (ttl <= 128) return 128;
    return 255;
}

static bool toDouble(const std::string& s, double& v) {
    if (s.empty()) return false;
    char* end = nullptr;
    v = std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

bool parseTsharkLine(const std::string& raw, PacketMetadata& out) {
    std::string line = raw;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
        if (c == '\t') { f.push_back(cur); cur.clear(); } else cur += c;
    }
    f.push_back(cur);
    if (f.size() < 6) return false;
    double ts = 0, ttl = 0, len = 0;
    if (!toDouble(f[0], ts)) return false;
    if (f[1].empty() || f[2].empty() || !toDouble(f[3], ttl)) return false;   // non-IP frame
    if (!toDouble(f[5], len)) return false;
    out.ts = ts;
    out.src = f[1];
    out.dst = f[2];
    // tshark may print several comma-separated values for tunnelled packets
    auto c1 = out.src.find(','); if (c1 != std::string::npos) out.src.resize(c1);
    auto c2 = out.dst.find(','); if (c2 != std::string::npos) out.dst.resize(c2);
    out.ttl = static_cast<int>(ttl);
    out.frame_len = static_cast<int>(len);
    double rtt = 0;
    out.ack_rtt_ms = toDouble(f[4], rtt) ? rtt * 1000.0 : kNaN;   // empty -> NaN, no crash
    out.estimated_hops = nearestTTLCeiling(out.ttl) - out.ttl;
    return true;
}

Ingestion::Ingestion(std::string local_ip, std::string fifo)
    : local_ip_(std::move(local_ip)), fifo_(std::move(fifo)) {}

Ingestion::~Ingestion() { stop(); }

bool Ingestion::start(int host_pid, const std::string& iface) {
    unlink(fifo_.c_str());
    if (mkfifo(fifo_.c_str(), 0600) != 0) {
        std::cerr << "[ingestion] mkfifo " << fifo_ << ": " << strerror(errno) << "\n";
        return false;
    }
    // Everything the child needs is built BEFORE fork(): the reader thread is
    // already running, so the child (a copy of a multi-threaded process) must not
    // allocate. It only calls async-signal-safe functions: setpgid/open/dup2/exec.
    const std::string pid_s = std::to_string(host_pid);
    const std::string err_path = "/tmp/tshark_engine.err";
    const char* argv[] = {"nsenter", "-t", pid_s.c_str(), "-n", "tshark", "-i", iface.c_str(),
                          "-s", "96", "-T", "fields", "-e", "frame.time_epoch", "-e", "ip.src",
                          "-e", "ip.dst", "-e", "ip.ttl", "-e", "tcp.analysis.ack_rtt",
                          "-e", "frame.len", "-l", nullptr};
    running_ = true;
    th_ = std::thread([this] { readLoop(); });

    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        int out = open(fifo_.c_str(), O_WRONLY);
        int err = open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (out < 0 || err < 0) _exit(126);
        dup2(out, STDOUT_FILENO);
        dup2(err, STDERR_FILENO);
        close(out); close(err);
        execvp("nsenter", const_cast<char* const*>(argv));
        _exit(127);
    }
    tshark_pid_ = pid;
    std::cerr << "[ingestion] tshark started in netns of pid " << host_pid
              << " on " << iface << " -> " << fifo_ << "\n";
    return pid > 0;
}

void Ingestion::stop() {
    if (tshark_pid_ > 0) {
        kill(-tshark_pid_, SIGTERM);
        kill(tshark_pid_, SIGTERM);
        waitpid(tshark_pid_, nullptr, 0);
        tshark_pid_ = -1;
    }
    running_ = false;
    if (th_.joinable()) th_.join();
}

void Ingestion::readLoop() {
    // O_RDWR keeps the FIFO open even before tshark connects (no blocking open,
    // no EOF if the writer restarts).
    int fd = open(fifo_.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) { std::cerr << "[ingestion] open fifo failed\n"; return; }
    std::string buf;
    char chunk[65536];
    while (running_) {
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 200) <= 0) continue;
        ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n <= 0) continue;
        buf.append(chunk, static_cast<size_t>(n));
        size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            ++lines_;
            PacketMetadata pm;
            if (parseTsharkLine(line, pm)) {
                ++parsed_;
                if (std::isnan(pm.ack_rtt_ms)) ++empty_rtt_;
                account(pm);
            }
        }
    }
    close(fd);
}

void Ingestion::account(const PacketMetadata& p) {
    bool inbound = p.dst == local_ip_;
    bool outbound = p.src == local_ip_;
    if (!inbound && !outbound) return;
    const std::string& peer = inbound ? p.src : p.dst;
    std::lock_guard<std::mutex> lk(mtx_);
    PeerStats& s = peers_[peer];
    double t = now_s();
    if (s.win_t0 == 0) s.win_t0 = t;
    if (inbound) {
        ++s.packets_in; s.bytes_in += p.frame_len; s.win_bin += p.frame_len;
        s.estimated_hops = p.estimated_hops;          // TTL only meaningful inbound
        if (!std::isnan(p.ack_rtt_ms) && p.ack_rtt_ms > 0) {
            s.ack_rtt_ema_ms = s.ack_rtt_ema_ms < 0 ? p.ack_rtt_ms
                                                    : 0.1 * p.ack_rtt_ms + 0.9 * s.ack_rtt_ema_ms;
            s.ack_rtt_min_ms = s.ack_rtt_min_ms < 0 ? p.ack_rtt_ms : std::min(s.ack_rtt_min_ms, p.ack_rtt_ms);
            ++s.ack_rtt_samples;
        }
    } else {
        ++s.packets_out; s.bytes_out += p.frame_len; s.win_bout += p.frame_len;
    }
    s.last_seen = t;
    if (t - s.win_t0 >= 1.0) {
        double dt = t - s.win_t0;
        s.rate_in_mbps = s.win_bin * 8 / 1e6 / dt;
        s.rate_out_mbps = s.win_bout * 8 / 1e6 / dt;
        s.win_t0 = t; s.win_bin = s.win_bout = 0;
    }
}

std::map<std::string, PeerStats> Ingestion::snapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return peers_;
}

}  // namespace are

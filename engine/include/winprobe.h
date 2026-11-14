// winprobe.h - client for live/winprobe.py, the Windows-side probe helper.
//
// The engine (WSL2) starts the helper through WSL interop and talks JSON lines
// over its stdin/stdout. Probes are real ICMP/ICMPv6 echo requests sent by the
// Windows ICMP API from the PC's own Wi-Fi address, with a chosen TTL, so the
// router where the TTL expires answers with "time exceeded".
#pragma once

#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "common.h"

namespace are {

struct ProbeSpec {
    std::string dst;
    int ttl = 64;
    int timeout_ms = 1000;
    double at_ms = 0;          // send offset inside the batch
};

struct ProbeReply {
    enum Kind { Timeout, TtlExceeded, Echo, Unreachable, Error } kind = Timeout;
    std::string from;
    double rtt_ms = kNaN;
    bool ok() const { return kind == TtlExceeded || kind == Echo; }
};

class WinProbe {
public:
    WinProbe() = default;
    ~WinProbe();
    // python: Linux path to python.exe (interop); script: Windows path of winprobe.py
    bool start(const std::string& python, const std::string& script_win_path);
    void stop();
    bool alive() const { return pid_ > 0 && alive_; }
    // send a batch and wait for every reply (thread-safe, batches may overlap)
    std::vector<ProbeReply> batch(const std::vector<ProbeSpec>& probes);
    void requestRdns(const std::vector<std::string>& ips);
    void requestWlan();
    std::map<std::string, std::string> rdns() const;
    std::string wlanJson() const;          // last netsh wlan result (JSON text)
    long probesSent() const { return probes_sent_; }

private:
    void readLoop();
    void sendLine(const std::string& s);
    int pid_ = -1, in_fd_ = -1, out_fd_ = -1;
    bool alive_ = false;
    std::thread th_;
    mutable std::mutex mtx_;
    std::mutex write_mtx_;
    std::condition_variable cv_;
    long next_bid_ = 1;
    struct Pending { std::vector<ProbeReply> replies; bool done = false; };
    std::map<long, Pending> pending_;
    std::map<std::string, std::string> rdns_;
    std::string wlan_ = "{}";
    long probes_sent_ = 0;
    bool hello_ = false;
};

}  // namespace are

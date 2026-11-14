// winprobe.cpp
#include "winprobe.h"

#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <iostream>

#include "nlohmann/json.hpp"

namespace are {

using json = nlohmann::json;

WinProbe::~WinProbe() { stop(); }

bool WinProbe::start(const std::string& python, const std::string& script) {
    int in_pipe[2], out_pipe[2];
    if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in_pipe[0], 0);
        dup2(out_pipe[1], 1);
        close(in_pipe[1]); close(out_pipe[0]);
        setpgid(0, 0);
        execl(python.c_str(), python.c_str(), "-u", script.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(in_pipe[0]); close(out_pipe[1]);
    if (pid < 0) return false;
    pid_ = pid; in_fd_ = in_pipe[1]; out_fd_ = out_pipe[0];
    alive_ = true;
    th_ = std::thread([this] { readLoop(); });
    // wait for the hello line
    std::unique_lock<std::mutex> lk(mtx_);
    cv_.wait_for(lk, std::chrono::seconds(20), [&] { return wlan_ != "{}" || !alive_ || hello_; });
    return alive_ && hello_;
}

void WinProbe::stop() {
    if (in_fd_ >= 0) {
        sendLine("{\"op\":\"quit\"}");
        close(in_fd_);
        in_fd_ = -1;
    }
    if (pid_ > 0) {
        for (int i = 0; i < 30; ++i) {
            if (waitpid(pid_, nullptr, WNOHANG) == pid_) { pid_ = -1; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (pid_ > 0) { kill(pid_, SIGTERM); waitpid(pid_, nullptr, 0); pid_ = -1; }
    }
    if (th_.joinable()) th_.join();
    if (out_fd_ >= 0) { close(out_fd_); out_fd_ = -1; }
}

void WinProbe::sendLine(const std::string& s) {
    std::lock_guard<std::mutex> lk(write_mtx_);
    if (in_fd_ < 0) return;
    std::string line = s + "\n";
    const char* p = line.data();
    size_t left = line.size();
    while (left) {
        ssize_t n = write(in_fd_, p, left);
        if (n <= 0) { if (errno == EINTR) continue; alive_ = false; return; }
        p += n; left -= static_cast<size_t>(n);
    }
}

void WinProbe::readLoop() {
    std::string buf;
    char chunk[65536];
    while (true) {
        pollfd p{out_fd_, POLLIN, 0};
        int pr = poll(&p, 1, 500);
        if (pr < 0 && errno != EINTR) break;
        if (pr <= 0) { if (pid_ > 0 && waitpid(pid_, nullptr, WNOHANG) == pid_) { pid_ = -1; break; } continue; }
        ssize_t n = read(out_fd_, chunk, sizeof(chunk));
        if (n <= 0) break;
        buf.append(chunk, static_cast<size_t>(n));
        size_t pos;
        while ((pos = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, pos);
            buf.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            json j;
            try { j = json::parse(line); } catch (...) { continue; }
            std::lock_guard<std::mutex> lk(mtx_);
            if (j.contains("hello")) { hello_ = true; }
            else if (j.contains("rdns")) {
                for (auto& [ip, name] : j["rdns"].items()) rdns_[ip] = name.get<std::string>();
            } else if (j.contains("wlan")) {
                wlan_ = j["wlan"].dump();
            } else if (j.contains("bid")) {
                long bid = j["bid"].get<long>();
                auto it = pending_.find(bid);
                if (it == pending_.end()) continue;
                if (j.value("done", false)) { it->second.done = true; }
                else {
                    size_t id = j.value("id", 0);
                    if (id < it->second.replies.size()) {
                        ProbeReply& r = it->second.replies[id];
                        std::string st = j.value("st", "to");
                        r.kind = st == "echo" ? ProbeReply::Echo : st == "ttl" ? ProbeReply::TtlExceeded
                               : st == "unr" ? ProbeReply::Unreachable : st == "err" ? ProbeReply::Error
                               : ProbeReply::Timeout;
                        r.from = j.value("from", "");
                        if (j.contains("rtt") && j["rtt"].is_number()) r.rtt_ms = j["rtt"].get<double>();
                    }
                }
            }
            cv_.notify_all();
        }
    }
    std::lock_guard<std::mutex> lk(mtx_);
    alive_ = false;
    cv_.notify_all();
}

std::vector<ProbeReply> WinProbe::batch(const std::vector<ProbeSpec>& probes) {
    if (probes.empty()) return {};
    long bid;
    json j;
    double max_wait_ms = 0;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!alive_) return std::vector<ProbeReply>(probes.size());
        bid = next_bid_++;
        pending_[bid].replies.assign(probes.size(), ProbeReply{});
    }
    j["op"] = "batch";
    j["bid"] = bid;
    j["probes"] = json::array();
    for (size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        j["probes"].push_back({{"id", i}, {"dst", p.dst}, {"ttl", p.ttl}, {"to", p.timeout_ms},
                               {"at", p.at_ms}});
        max_wait_ms = std::max(max_wait_ms, p.at_ms + p.timeout_ms);
    }
    sendLine(j.dump());
    std::unique_lock<std::mutex> lk(mtx_);
    probes_sent_ += static_cast<long>(probes.size());
    cv_.wait_for(lk, std::chrono::milliseconds(static_cast<long>(max_wait_ms) + 4000),
                 [&] { return pending_[bid].done || !alive_; });
    auto out = std::move(pending_[bid].replies);
    pending_.erase(bid);
    return out;
}

void WinProbe::requestRdns(const std::vector<std::string>& ips) {
    if (ips.empty()) return;
    sendLine(json{{"op", "rdns"}, {"ips", ips}}.dump());
}

void WinProbe::requestWlan() { sendLine("{\"op\":\"wlan\"}"); }

std::map<std::string, std::string> WinProbe::rdns() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return rdns_;
}

std::string WinProbe::wlanJson() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return wlan_;
}

}  // namespace are

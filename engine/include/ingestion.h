// ingestion.h - passive telemetry: tshark -> FIFO -> async C++ parser (spec 2).
//
// tshark runs inside the probe host's network namespace with exactly the spec
// command:
//   tshark -i <if> -s 96 -T fields -e frame.time_epoch -e ip.src -e ip.dst
//          -e ip.ttl -e tcp.analysis.ack_rtt -e frame.len -l > /tmp/tshark_stream
// The parser thread reads the FIFO line by line. Empty fields (ack_rtt on
// non-ACK packets, ip.* on non-IP frames) are handled explicitly.
// estimated_hops = nearest initial TTL ceiling (64/128/255) - observed TTL.
// The switches decrement TTL (OpenFlow DEC_NW_TTL), so hops are real.
#pragma once

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace are {

struct PacketMetadata {
    double ts = 0.0;
    std::string src, dst;
    int ttl = -1;
    double ack_rtt_ms;        // NaN when the field is empty
    int frame_len = 0;
    int estimated_hops = -1;
};

int nearestTTLCeiling(int ttl);
// Parse one tab-separated tshark line. Returns false for unusable lines.
bool parseTsharkLine(const std::string& line, PacketMetadata& out);

// Per remote peer view ("connection monitoring").
struct PeerStats {
    long packets_in = 0, packets_out = 0;
    double bytes_in = 0, bytes_out = 0;
    int estimated_hops = -1;          // from packets arriving from the peer
    double ack_rtt_ema_ms = -1;       // TCP ACK RTT (passive latency)
    double ack_rtt_min_ms = -1;
    long ack_rtt_samples = 0;
    double last_seen = 0;
    double rate_in_mbps = 0, rate_out_mbps = 0;   // over the last window
    // window bookkeeping
    double win_t0 = 0, win_bin = 0, win_bout = 0;
};

class Ingestion {
public:
    Ingestion(std::string local_ip, std::string fifo = "/tmp/tshark_stream");
    ~Ingestion();
    // Create FIFO, start the reader, then launch tshark in the host netns.
    bool start(int host_pid, const std::string& iface);
    void stop();
    std::map<std::string, PeerStats> snapshot() const;
    long lines() const { return lines_; }
    long parsed() const { return parsed_; }
    long emptyRtt() const { return empty_rtt_; }

private:
    void readLoop();
    void account(const PacketMetadata& p);
    std::string local_ip_, fifo_;
    std::atomic<bool> running_{false};
    std::thread th_;
    int tshark_pid_ = -1;
    mutable std::mutex mtx_;
    std::map<std::string, PeerStats> peers_;
    std::atomic<long> lines_{0}, parsed_{0}, empty_rtt_{0};
};

}  // namespace are

// live_capture.h - passive ingestion of the PC's real traffic (live mode).
//
// tshark runs on Windows on the Wi-Fi adapter (Npcap) and its field output is
// piped into a FIFO in WSL. The first six fields are exactly the spec's
// (frame.time_epoch, ip.src, ip.dst, ip.ttl, tcp.analysis.ack_rtt, frame.len);
// the live mode appends IPv6, ports, protocol stack, TLS/QUIC SNI, DNS answers,
// retransmissions and the TCP handshake RTT so each remote host can be named
// and classified. Only header fields are read; no payload is stored.
#pragma once

#include <atomic>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace are {

// tshark -e arguments, in this order (live_capture.cpp parses by index)
extern const std::vector<std::string> kLiveTsharkFields;

struct LivePacket {
    double ts = 0;
    std::string src, dst;            // IPv4 or IPv6
    int family = 4;
    int ttl = -1;                    // ip.ttl / ipv6.hlim
    double ack_rtt_ms = -1, initial_rtt_ms = -1;
    int len = 0;
    std::string protocols;           // frame.protocols, e.g. eth:ethertype:ip:udp:quic
    int sport = -1, dport = -1;
    bool udp = false, tcp = false;
    std::string sni;
    bool dns_response = false;
    std::string dns_name;
    std::vector<std::string> dns_ips;
    bool retrans = false;
    bool icmp = false;
};

// Split one tab-separated line; false if it is not a usable IP packet.
bool parseLiveLine(const std::string& line, LivePacket& out);

struct RemoteStats {
    std::string ip;
    int family = 4;
    long pk_in = 0, pk_out = 0;
    double by_in = 0, by_out = 0;
    double rate_in_mbps = 0, rate_out_mbps = 0;     // last 2 s
    std::deque<std::pair<long, double>> sec_bytes; // (epoch second, bytes) last 60 s
    int ttl_in = -1, est_hops = -1;                 // TTL of packets from the host
    double ack_rtt_ema_ms = -1, ack_rtt_min_ms = -1;
    long ack_rtt_samples = 0;
    double initial_rtt_ms = -1;                     // TCP SYN -> ACK handshake, min
    long retrans = 0, tcp_data_out = 0;
    std::string sni, dns_name;
    std::map<std::string, long> proto;              // top protocol -> packets
    std::set<int> remote_ports;
    int local_port = -1;
    bool icmp_only = true;                          // only ICMP seen (probe replies)
    double first_seen = 0, last_seen = 0;
    double win_t0 = 0, win_in = 0, win_out = 0;

    double bytes60(long now_sec) const;
};

struct CaptureTotals {
    long lines = 0, parsed = 0, empty_ack_rtt = 0, packets = 0;
    long probe_pkts = 0;                 // ICMP (engine probes + replies)
    double rate_in_mbps = 0, rate_out_mbps = 0, peak_mbps = 0;
    double rate_v4_mbps = 0, rate_v6_mbps = 0;
    double pps = 0;
    double last_packet_t = 0;
};

class LiveCapture {
public:
    LiveCapture(std::set<std::string> local_ips, std::string fifo);
    ~LiveCapture();
    bool start();                        // create FIFO and the reader thread
    void stop();
    std::map<std::string, RemoteStats> snapshot() const;
    CaptureTotals totals() const;
    // application label from names / protocols / ports
    static std::string appOf(const RemoteStats& r, const std::map<int, int>& p2p_ports);
    std::map<int, int> p2pPorts() const;   // local port -> distinct remote hosts (UDP/TCP high ports)

private:
    void readLoop();
    void account(const LivePacket& p);
    std::set<std::string> local_;              // canonical text of the local addresses
    std::set<uint64_t> local_v6_net_;          // their IPv6 /64 prefixes (binary)
    std::string fifo_;
    std::atomic<bool> running_{false};
    std::thread th_;
    mutable std::mutex mtx_;
    std::map<std::string, RemoteStats> remotes_;
    std::map<std::string, std::string> dns_names_;    // ip -> name from DNS answers
    std::map<int, std::set<std::string>> port_peers_; // local port -> remote ips
    CaptureTotals tot_;
    double win_t0_ = 0, win_in_ = 0, win_out_ = 0, win_v4_ = 0, win_v6_ = 0, win_pk_ = 0;
};

bool isPublicIp(const std::string& ip);
std::string canonIp(const std::string& ip);   // text form of the binary address

}  // namespace are

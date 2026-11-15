// live_capture.cpp
#include "live_capture.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <iostream>

#include "common.h"

namespace are {

const std::vector<std::string> kLiveTsharkFields = {
    // spec fields (section 2), same order as the Mininet ingestion
    "frame.time_epoch", "ip.src", "ip.dst", "ip.ttl", "tcp.analysis.ack_rtt", "frame.len",
    // live-mode additions
    "ipv6.src", "ipv6.dst", "ipv6.hlim", "frame.protocols",
    "tcp.srcport", "tcp.dstport", "udp.srcport", "udp.dstport",
    "tls.handshake.extensions_server_name",
    "dns.flags.response", "dns.qry.name", "dns.a", "dns.aaaa",
    "tcp.analysis.retransmission", "tcp.analysis.initial_rtt"};

namespace {

bool toD(const std::string& s, double& v) {
    if (s.empty()) return false;
    char* e = nullptr;
    v = std::strtod(s.c_str(), &e);
    return e && (*e == '\0' || *e == ',');
}
int toI(const std::string& s) {
    double v;
    return toD(s, v) ? static_cast<int>(v) : -1;
}
std::string first(const std::string& s) {
    auto c = s.find(',');
    return c == std::string::npos ? s : s.substr(0, c);
}
std::vector<std::string> splitc(const std::string& s) {
    std::vector<std::string> v;
    std::string cur;
    for (char c : s) {
        if (c == ',') { if (!cur.empty()) v.push_back(cur); cur.clear(); }
        else cur += c;
    }
    if (!cur.empty()) v.push_back(cur);
    return v;
}
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
bool truthy(const std::string& s) {
    std::string f = lower(first(s));
    return f == "1" || f == "true";
}
bool endsWith(const std::string& s, const std::string& suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}
bool contains(const std::string& s, const std::string& x) { return s.find(x) != std::string::npos; }

// protocol label from frame.protocols (deepest known application protocol)
std::string topProto(const std::string& stack) {
    static const std::vector<std::string> known = {
        "bittorrent", "bt-utp", "bt-dht", "quic", "tls", "http2", "http", "dns", "mdns", "ssdp",
        "stun", "rtp", "ntp", "ssh", "smb2", "icmpv6", "icmp"};
    std::vector<std::string> parts;
    std::string cur;
    for (char c : stack) { if (c == ':') { parts.push_back(cur); cur.clear(); } else cur += c; }
    parts.push_back(cur);
    for (auto it = parts.rbegin(); it != parts.rend(); ++it)
        for (auto& k : known) if (*it == k) return k;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it)
        if (*it == "tcp" || *it == "udp") return *it;
    return "other";
}

}  // namespace

// Canonical text form via the binary address, so "2001:db8:0:0:0:0:0:1",
// "2001:DB8::1" and "2001:db8::1" are the same key (IPv4 is normalised too).
std::string canonIp(const std::string& ip) {
    if (ip.find(':') != std::string::npos) {
        in6_addr a{};
        char buf[INET6_ADDRSTRLEN];
        if (inet_pton(AF_INET6, ip.c_str(), &a) == 1 && inet_ntop(AF_INET6, &a, buf, sizeof(buf))) return buf;
        return ip;
    }
    in_addr a{};
    char buf[INET_ADDRSTRLEN];
    if (inet_pton(AF_INET, ip.c_str(), &a) == 1 && inet_ntop(AF_INET, &a, buf, sizeof(buf))) return buf;
    return ip;
}

bool isPublicIp(const std::string& ip) {
    if (ip.find(':') != std::string::npos) {
        in6_addr a{};
        if (inet_pton(AF_INET6, ip.c_str(), &a) != 1) return false;
        uint8_t b0 = a.s6_addr[0], b1 = a.s6_addr[1];
        if ((b0 & 0xe0) != 0x20) return false;          // only 2000::/3 global unicast
        (void)b1;
        return true;
    }
    in_addr a{};
    if (inet_pton(AF_INET, ip.c_str(), &a) != 1) return false;
    uint32_t x = ntohl(a.s_addr);
    auto in = [&](uint32_t net, int bits) { return (x >> (32 - bits)) == (net >> (32 - bits)); };
    if (in(0x0A000000, 8) || in(0xAC100000, 12) || in(0xC0A80000, 16) || in(0x7F000000, 8) ||
        in(0xA9FE0000, 16) || in(0x64400000, 10) || x >= 0xE0000000 || x == 0)
        return false;
    return true;
}

bool parseLiveLine(const std::string& raw, LivePacket& p) {
    std::string line = raw;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::vector<std::string> f;
    std::string cur;
    for (char c : line) {
        if (c == '\t') { f.push_back(cur); cur.clear(); } else cur += c;
    }
    f.push_back(cur);
    if (f.size() < kLiveTsharkFields.size()) return false;
    if (!toD(f[0], p.ts)) return false;
    double len = 0;
    if (!toD(f[5], len)) return false;
    p.len = static_cast<int>(len);
    if (!f[1].empty() && !f[2].empty()) {
        p.family = 4; p.src = canonIp(first(f[1])); p.dst = canonIp(first(f[2])); p.ttl = toI(f[3]);
    } else if (!f[6].empty() && !f[7].empty()) {
        p.family = 6; p.src = canonIp(first(f[6])); p.dst = canonIp(first(f[7])); p.ttl = toI(f[8]);
    } else {
        return false;                                         // ARP etc.
    }
    double v;
    p.ack_rtt_ms = toD(f[4], v) ? v * 1000.0 : -1;
    p.initial_rtt_ms = toD(f[20], v) ? v * 1000.0 : -1;
    p.protocols = f[9];
    p.tcp = !f[10].empty();
    p.udp = !p.tcp && !f[12].empty();
    if (p.tcp) { p.sport = toI(f[10]); p.dport = toI(f[11]); }
    else if (p.udp) { p.sport = toI(f[12]); p.dport = toI(f[13]); }
    p.sni = lower(first(f[14]));
    p.dns_response = truthy(f[15]);
    p.dns_name = lower(first(f[16]));
    p.dns_ips.clear();
    for (auto& a : splitc(f[17])) p.dns_ips.push_back(a);
    for (auto& a : splitc(f[18])) p.dns_ips.push_back(a);
    p.retrans = !f[19].empty();                               // FT_NONE: present -> non-empty
    p.icmp = contains(p.protocols, ":icmp");
    return true;
}

double RemoteStats::bytes60(long now_sec) const {
    double s = 0;
    for (auto& [sec, b] : sec_bytes) if (now_sec - sec < 60) s += b;
    return s;
}

LiveCapture::LiveCapture(std::set<std::string> local_ips, std::string fifo)
    : fifo_(std::move(fifo)) {
    for (auto& ip : local_ips) {
        local_.insert(canonIp(ip));
        in6_addr a{};
        if (ip.find(':') != std::string::npos && inet_pton(AF_INET6, ip.c_str(), &a) == 1) {
            // compare by binary /64, not by text
            uint64_t hi;
            std::memcpy(&hi, a.s6_addr, 8);
            local_v6_net_.insert(hi);
        }
    }
}

LiveCapture::~LiveCapture() { stop(); }

bool LiveCapture::start() {
    // Owner-only. The writer (run_live.ps1 -> `wsl -u root`) is root, so nothing
    // needs the pipe to be world-writable; any other local user could otherwise
    // inject forged packet lines into the engine. unlink + mkfifo(O_EXCL-like) means
    // a pre-planted symlink is removed, and a race re-creating it makes mkfifo fail.
    unlink(fifo_.c_str());
    if (mkfifo(fifo_.c_str(), 0600) != 0) {
        std::cerr << "[capture] mkfifo " << fifo_ << ": " << strerror(errno) << "\n";
        return false;
    }
    struct stat st{};
    if (lstat(fifo_.c_str(), &st) != 0 || !S_ISFIFO(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 0077) != 0) {
        std::cerr << "[capture] " << fifo_ << " is not a private FIFO owned by this process\n";
        return false;
    }
    running_ = true;
    th_ = std::thread([this] { readLoop(); });
    return true;
}

void LiveCapture::stop() {
    running_ = false;
    if (th_.joinable()) th_.join();
    unlink(fifo_.c_str());
}

void LiveCapture::readLoop() {
    int fd = open(fifo_.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) { std::cerr << "[capture] open fifo failed\n"; return; }
    std::string buf;
    char chunk[1 << 16];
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
            LivePacket pk;
            bool ok = parseLiveLine(line, pk);
            std::lock_guard<std::mutex> lk(mtx_);
            ++tot_.lines;
            if (!ok) continue;
            ++tot_.parsed;
            if (pk.ack_rtt_ms < 0) ++tot_.empty_ack_rtt;
            account(pk);
        }
        if (buf.size() > (1 << 20)) buf.clear();   // garbage without newlines
    }
    close(fd);
}

// caller holds mtx_
void LiveCapture::account(const LivePacket& p) {
    auto isLocal = [&](const std::string& ip) {
        if (local_.count(ip)) return true;           // ip is already canonical (parseLiveLine)
        if (ip.find(':') != std::string::npos) {     // same /64 as a configured address (privacy addresses)
            in6_addr a{};
            if (inet_pton(AF_INET6, ip.c_str(), &a) != 1) return false;
            uint64_t hi;
            std::memcpy(&hi, a.s6_addr, 8);
            return local_v6_net_.count(hi) > 0;
        }
        return false;
    };
    double t = now_s();
    ++tot_.packets;
    tot_.last_packet_t = t;
    if (p.dns_response && !p.dns_name.empty())
        for (auto& ip : p.dns_ips) dns_names_[ip] = p.dns_name;

    bool in = isLocal(p.dst), out = isLocal(p.src);
    // totals window (all IP traffic on the adapter)
    if (win_t0_ == 0) win_t0_ = t;
    if (in) win_in_ += p.len;
    if (out) win_out_ += p.len;
    (p.family == 6 ? win_v6_ : win_v4_) += p.len;
    win_pk_ += 1;
    if (t - win_t0_ >= 1.0) {
        double dt = t - win_t0_;
        tot_.rate_in_mbps = win_in_ * 8 / 1e6 / dt;
        tot_.rate_out_mbps = win_out_ * 8 / 1e6 / dt;
        tot_.rate_v4_mbps = win_v4_ * 8 / 1e6 / dt;
        tot_.rate_v6_mbps = win_v6_ * 8 / 1e6 / dt;
        tot_.pps = win_pk_ / dt;
        tot_.peak_mbps = std::max(tot_.peak_mbps, tot_.rate_in_mbps + tot_.rate_out_mbps);
        win_t0_ = t; win_in_ = win_out_ = win_v4_ = win_v6_ = win_pk_ = 0;
    }
    if (p.icmp) { ++tot_.probe_pkts; return; }   // engine probes / router replies
    if (in == out) return;                        // not to/from this PC, or local loop
    const std::string& peer = in ? p.src : p.dst;
    if (!isPublicIp(peer)) return;                // LAN, multicast, link-local

    RemoteStats& r = remotes_[peer];
    if (r.ip.empty()) { r.ip = peer; r.family = p.family; r.first_seen = t; }
    r.last_seen = t;
    r.icmp_only = false;
    long sec = static_cast<long>(p.ts);
    if (r.sec_bytes.empty() || r.sec_bytes.back().first != sec) r.sec_bytes.push_back({sec, 0.0});
    r.sec_bytes.back().second += p.len;
    while (!r.sec_bytes.empty() && sec - r.sec_bytes.front().first >= 60) r.sec_bytes.pop_front();
    if (r.win_t0 == 0) r.win_t0 = t;
    if (in) {
        ++r.pk_in; r.by_in += p.len; r.win_in += p.len;
        if (p.ttl > 0) {
            r.ttl_in = p.ttl;
            int ceil = p.ttl <= 64 ? 64 : (p.ttl <= 128 ? 128 : 255);
            r.est_hops = ceil - p.ttl;
        }
        if (p.ack_rtt_ms > 0) {
            r.ack_rtt_ema_ms = r.ack_rtt_ema_ms < 0 ? p.ack_rtt_ms : 0.1 * p.ack_rtt_ms + 0.9 * r.ack_rtt_ema_ms;
            r.ack_rtt_min_ms = r.ack_rtt_min_ms < 0 ? p.ack_rtt_ms : std::min(r.ack_rtt_min_ms, p.ack_rtt_ms);
            ++r.ack_rtt_samples;
        }
    } else {
        ++r.pk_out; r.by_out += p.len; r.win_out += p.len;
        if (p.tcp && p.len > 80) ++r.tcp_data_out;
        if (p.retrans) ++r.retrans;
        if (!p.sni.empty()) r.sni = p.sni;
    }
    if (p.initial_rtt_ms > 0)
        r.initial_rtt_ms = r.initial_rtt_ms < 0 ? p.initial_rtt_ms : std::min(r.initial_rtt_ms, p.initial_rtt_ms);
    if (in && p.retrans) ++r.retrans;
    ++r.proto[topProto(p.protocols)];
    int lport = in ? p.dport : p.sport, rport = in ? p.sport : p.dport;
    if (rport > 0 && r.remote_ports.size() < 32) r.remote_ports.insert(rport);
    if (lport > 0) r.local_port = lport;
    if (lport >= 1024 && rport >= 1024) {
        auto& s = port_peers_[lport];
        if (s.size() < 4096) s.insert(peer);
    }
    auto dn = dns_names_.find(peer);
    if (dn != dns_names_.end()) r.dns_name = dn->second;
    if (t - r.win_t0 >= 2.0) {
        double dt = t - r.win_t0;
        r.rate_in_mbps = r.win_in * 8 / 1e6 / dt;
        r.rate_out_mbps = r.win_out * 8 / 1e6 / dt;
        r.win_t0 = t; r.win_in = r.win_out = 0;
    }
}

std::map<std::string, RemoteStats> LiveCapture::snapshot() const {
    std::lock_guard<std::mutex> lk(mtx_);
    auto snap = remotes_;
    double t = now_s();
    for (auto& [ip, r] : snap)                      // idle hosts: rate decays to 0
        if (t - r.last_seen > 3.0) { r.rate_in_mbps = 0; r.rate_out_mbps = 0; }
    return snap;
}

CaptureTotals LiveCapture::totals() const {
    std::lock_guard<std::mutex> lk(mtx_);
    CaptureTotals c = tot_;
    if (now_s() - c.last_packet_t > 3.0) { c.rate_in_mbps = c.rate_out_mbps = c.pps = 0; }
    return c;
}

std::map<int, int> LiveCapture::p2pPorts() const {
    std::lock_guard<std::mutex> lk(mtx_);
    std::map<int, int> out;
    for (auto& [port, peers] : port_peers_)
        if (peers.size() >= 8) out[port] = static_cast<int>(peers.size());
    return out;
}

std::string LiveCapture::appOf(const RemoteStats& r, const std::map<int, int>& p2p) {
    std::string n = !r.sni.empty() ? r.sni : r.dns_name;
    struct Rule { const char* suffix; const char* app; };
    static const Rule rules[] = {
        {"googlevideo.com", "YouTube video"}, {"youtube.com", "YouTube"}, {"ytimg.com", "YouTube"},
        {"ggpht.com", "YouTube"}, {"youtubei.googleapis.com", "YouTube"},
        {"nflxvideo.net", "Netflix video"}, {"netflix.com", "Netflix"}, {"nflxso.net", "Netflix"},
        {"primevideo.com", "Prime Video"}, {"aiv-cdn.net", "Prime Video"}, {"aiv-delivery.net", "Prime Video"},
        {"hotstar.com", "Hotstar"}, {"jiocinema.com", "JioCinema"}, {"ttvnw.net", "Twitch video"},
        {"twitch.tv", "Twitch"}, {"spotify.com", "Spotify"}, {"scdn.co", "Spotify"},
        {"steamcontent.com", "Steam download"}, {"steampowered.com", "Steam"}, {"steamserver.net", "Steam"},
        {"discord.gg", "Discord"}, {"discord.com", "Discord"}, {"discordapp.com", "Discord"},
        {"whatsapp.net", "WhatsApp"}, {"whatsapp.com", "WhatsApp"}, {"fbcdn.net", "Facebook/Instagram"},
        {"facebook.com", "Facebook"}, {"instagram.com", "Instagram"}, {"cdninstagram.com", "Instagram"},
        {"windowsupdate.com", "Windows Update"}, {"delivery.mp.microsoft.com", "Windows Update"},
        {"microsoft.com", "Microsoft"}, {"live.com", "Microsoft"}, {"office.com", "Microsoft 365"},
        {"github.com", "GitHub"}, {"githubusercontent.com", "GitHub"}, {"zoom.us", "Zoom"},
        {"teams.microsoft.com", "Teams"}, {"googleapis.com", "Google"}, {"gstatic.com", "Google"},
        {"google.com", "Google"}, {"cloudflare.com", "Cloudflare"}, {"akamaized.net", "Akamai CDN"},
        {"akamaihd.net", "Akamai CDN"}, {"amazonaws.com", "AWS"}, {"cloudfront.net", "CloudFront CDN"}};
    if (!n.empty())
        for (auto& rl : rules)
            if (n == rl.suffix || endsWith(n, std::string(".") + rl.suffix)) return rl.app;
    std::string top;
    long best = -1;
    for (auto& [k, v] : r.proto) if (v > best) { best = v; top = k; }
    if (r.proto.count("bittorrent") || r.proto.count("bt-utp") || r.proto.count("bt-dht")) return "BitTorrent";
    if (n.empty() && r.local_port >= 1024 && p2p.count(r.local_port)) return "P2P (likely torrent)";
    if (top == "quic") return "QUIC";
    if (top == "tls") return "HTTPS";
    if (top == "http" || top == "http2") return "HTTP";
    if (top == "dns") return "DNS";
    if (top == "stun" || top == "rtp") return "Real-time media";
    if (top == "tcp") return "TCP";
    if (top == "udp") return "UDP";
    return top.empty() ? "other" : top;
}

}  // namespace are

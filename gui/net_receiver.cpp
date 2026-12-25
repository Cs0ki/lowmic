#include "net_receiver.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstring>
#include <ctime>
#include <sstream>

namespace lowmic {

namespace {

constexpr uint8_t kMagic0 = 'L';
constexpr uint8_t kMagic1 = 'M';
constexpr size_t  kHdrSize = 12;

constexpr uint8_t kTypeAudio  = 0x01;
constexpr uint8_t kTypePing   = 0x02;
constexpr uint8_t kTypePong   = 0x03;
constexpr uint8_t kTypeConfig = 0x04;
constexpr uint8_t kTypeBye    = 0x05;

int64_t now_ns() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

uint32_t get_u32_le(const uint8_t *p) {
    return static_cast<uint32_t>(p[0])
         | (static_cast<uint32_t>(p[1]) << 8)
         | (static_cast<uint32_t>(p[2]) << 16)
         | (static_cast<uint32_t>(p[3]) << 24);
}

void put_u16_le(uint8_t *p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
}

void put_u32_le(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

bool read_exact(int fd, uint8_t *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

void build_pong(uint8_t out[29], const uint8_t client_ts[8], const lowmic_stats_t &st) {
    std::memset(out, 0, 29);
    out[0] = kMagic0;
    out[1] = kMagic1;
    out[2] = kTypePong;
    std::memcpy(out + 12, client_ts, 8);
    uint32_t fbits = 0;
    std::memcpy(&fbits, &st.buf_ms, 4);
    put_u32_le(out + 20, fbits);
    put_u32_le(out + 24, static_cast<uint32_t>(st.overflows + st.underruns));
    out[28] = st.pw_active ? 1 : 0;
}

bool extract_json_float(const std::string &s, const char *key, float &val) {
    auto pos = s.find(key);
    if (pos == std::string::npos) return false;
    pos = s.find(':', pos);
    if (pos == std::string::npos) return false;
    try {
        val = std::stof(s.substr(pos + 1));
        return true;
    } catch (...) {
        return false;
    }
}

bool extract_json_bool(const std::string &s, const char *key, bool &val) {
    auto pos = s.find(key);
    if (pos == std::string::npos) return false;
    pos = s.find(':', pos);
    if (pos == std::string::npos) return false;
    std::string tail = s.substr(pos + 1, 10);
    if (tail.find("true") != std::string::npos) { val = true; return true; }
    if (tail.find("false") != std::string::npos) { val = false; return true; }
    return false;
}

} // namespace

NetReceiver::NetReceiver(lowmic_ring_t *ring, int udp_port, int tcp_port, int disc_port)
    : ring_(ring), udp_port_(udp_port), tcp_port_(tcp_port), disc_port_(disc_port) {}

NetReceiver::~NetReceiver() {
    stop();
}

std::string NetReceiver::preferred_lan_ip() {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return "127.0.0.1";
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(80);
    inet_pton(AF_INET, "1.1.1.1", &dst.sin_addr);
    std::string ip = "127.0.0.1";
    if (connect(s, reinterpret_cast<sockaddr *>(&dst), sizeof(dst)) == 0) {
        sockaddr_in loc{};
        socklen_t len = sizeof(loc);
        if (getsockname(s, reinterpret_cast<sockaddr *>(&loc), &len) == 0) {
            char buf[INET_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET, &loc.sin_addr, buf, sizeof(buf))) {
                ip = buf;
            }
        }
    }
    close(s);
    return ip;
}

bool NetReceiver::start(std::string &err_out) {
    if (running_.exchange(true)) return true;

    auto bind_sock = [](int type, int port) -> int {
        int fd = socket(AF_INET, type, 0);
        if (fd < 0) return -1;
        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(static_cast<uint16_t>(port));
        if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
            close(fd);
            return -1;
        }
        return fd;
    };

    udp_fd_ = bind_sock(SOCK_DGRAM, udp_port_);
    if (udp_fd_ < 0) {
        err_out = "Failed to bind UDP port " + std::to_string(udp_port_) + " (is CLI ./lowmic already running?)";
        running_.store(false);
        return false;
    }
    int rcvbuf = 256 * 1024;
    setsockopt(udp_fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    tcp_fd_ = bind_sock(SOCK_STREAM, tcp_port_);
    if (tcp_fd_ >= 0) {
        listen(tcp_fd_, 4);
    }

    disc_fd_ = bind_sock(SOCK_DGRAM, disc_port_);

    udp_thread_ = std::thread(&NetReceiver::udp_loop, this);
    if (tcp_fd_ >= 0) tcp_thread_ = std::thread(&NetReceiver::tcp_loop, this);
    if (disc_fd_ >= 0) disc_thread_ = std::thread(&NetReceiver::disc_loop, this);
    return true;
}

void NetReceiver::stop() {
    if (!running_.exchange(false)) return;
    if (udp_fd_ >= 0) { shutdown(udp_fd_, SHUT_RDWR); close(udp_fd_); udp_fd_ = -1; }
    if (tcp_fd_ >= 0) { shutdown(tcp_fd_, SHUT_RDWR); close(tcp_fd_); tcp_fd_ = -1; }
    if (disc_fd_ >= 0) { shutdown(disc_fd_, SHUT_RDWR); close(disc_fd_); disc_fd_ = -1; }
    if (udp_thread_.joinable()) udp_thread_.join();
    if (tcp_thread_.joinable()) tcp_thread_.join();
    if (disc_thread_.joinable()) disc_thread_.join();
}

ReceiverStatus NetReceiver::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    ReceiverStatus out = st_;
    if (out.connected && (now_ns() - last_seen_ns_) > 3000000000LL) {
        out.connected = false;
    }
    return out;
}

void NetReceiver::mark_active(const char *transport, const std::string &addr, uint32_t sr) {
    std::lock_guard<std::mutex> lk(mu_);
    st_.connected = true;
    st_.transport = transport;
    st_.remote_addr = addr;
    if (sr >= 8000 && sr <= 192000) st_.sample_rate = sr;
    st_.packets++;
    last_seen_ns_ = now_ns();
}

void NetReceiver::mark_disconnected(const std::string &addr) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (st_.remote_addr == addr) {
            st_.connected = false;
            has_udp_seq_ = false;
        }
    }
    lowmic_ring_reset(ring_);
}

void NetReceiver::apply_json_config(const char *data, size_t len) {
    std::string s(data, len);
    if (s.find("\"turbo\"") != std::string::npos) lowmic_ring_set_target_ms(ring_, 10);
    else if (s.find("\"balanced\"") != std::string::npos) lowmic_ring_set_target_ms(ring_, 20);
    else if (s.find("\"stable\"") != std::string::npos) lowmic_ring_set_target_ms(ring_, 40);

    float gain = 1.0f, gate = -96.0f;
    bool muted = false;
    bool has_g = extract_json_float(s, "\"gain\"", gain);
    bool has_gt = extract_json_float(s, "\"gateDb\"", gate);
    bool has_m = extract_json_bool(s, "\"muted\"", muted);
    if (has_g || has_gt || has_m) {
        lowmic_ring_set_dsp(ring_, gain, gate, muted ? 1 : 0);
    }
}

void NetReceiver::udp_loop() {
    uint8_t buf[8192];
    uint32_t cur_rate = 48000;

    while (running_.load()) {
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(udp_fd_, buf, sizeof(buf), 0, reinterpret_cast<sockaddr *>(&src), &slen);
        if (n < static_cast<ssize_t>(kHdrSize)) {
            if (!running_.load()) break;
            continue;
        }
        if (buf[0] != kMagic0 || buf[1] != kMagic1) continue;

        uint8_t type = buf[2];
        uint32_t sr = get_u32_le(buf + 4);
        uint32_t seq = get_u32_le(buf + 8);
        char ipbuf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
        std::string addr = std::string(ipbuf) + ":" + std::to_string(ntohs(src.sin_port));

        if (type == kTypeAudio) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (has_udp_seq_ && st_.remote_addr == addr) {
                    int32_t diff = static_cast<int32_t>(seq - last_udp_seq_);
                    if (diff <= 0 && diff > -1000) continue;
                }
                last_udp_seq_ = seq;
                has_udp_seq_ = true;
            }
            if (sr >= 8000 && sr <= 192000 && sr != cur_rate) {
                cur_rate = sr;
                lowmic_ring_set_in_rate(ring_, cur_rate);
            }
            size_t samples = static_cast<size_t>(n - kHdrSize) / 2;
            lowmic_ring_push_i16(ring_, reinterpret_cast<const int16_t *>(buf + kHdrSize), samples);
            mark_active("Wi-Fi UDP", addr, cur_rate);
        } else if (type == kTypePing && n >= static_cast<ssize_t>(kHdrSize + 8)) {
            lowmic_stats_t st{};
            lowmic_ring_get_stats(ring_, &st);
            uint8_t pong[29];
            build_pong(pong, buf + kHdrSize, st);
            sendto(udp_fd_, pong, sizeof(pong), 0, reinterpret_cast<sockaddr *>(&src), slen);
        } else if (type == kTypeConfig) {
            apply_json_config(reinterpret_cast<const char *>(buf + kHdrSize), static_cast<size_t>(n - kHdrSize));
        } else if (type == kTypeBye) {
            mark_disconnected(addr);
        }
    }
}

void NetReceiver::tcp_loop() {
    while (running_.load()) {
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        int cfd = accept(tcp_fd_, reinterpret_cast<sockaddr *>(&src), &slen);
        if (cfd < 0) {
            if (!running_.load()) break;
            continue;
        }
        int one = 1;
        setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        char ipbuf[INET_ADDRSTRLEN]{};
        inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
        std::string addr = std::string(ipbuf) + ":" + std::to_string(ntohs(src.sin_port));
        std::thread(&NetReceiver::handle_tcp_client, this, cfd, addr).detach();
    }
}

void NetReceiver::handle_tcp_client(int cfd, std::string addr) {
    uint8_t lenbuf[2];
    uint8_t pkt[16384];
    uint32_t cur_rate = 48000;

    while (running_.load()) {
        if (!read_exact(cfd, lenbuf, 2)) break;
        uint16_t plen = static_cast<uint16_t>(lenbuf[0] | (lenbuf[1] << 8));
        if (plen < kHdrSize || plen > sizeof(pkt)) break;
        if (!read_exact(cfd, pkt, plen)) break;
        if (pkt[0] != kMagic0 || pkt[1] != kMagic1) continue;

        uint8_t type = pkt[2];
        uint32_t sr = get_u32_le(pkt + 4);
        if (type == kTypeAudio) {
            if (sr >= 8000 && sr <= 192000 && sr != cur_rate) {
                cur_rate = sr;
                lowmic_ring_set_in_rate(ring_, cur_rate);
            }
            size_t samples = static_cast<size_t>(plen - kHdrSize) / 2;
            lowmic_ring_push_i16(ring_, reinterpret_cast<const int16_t *>(pkt + kHdrSize), samples);
            mark_active("USB TCP", addr, cur_rate);
        } else if (type == kTypePing && plen >= kHdrSize + 8) {
            lowmic_stats_t st{};
            lowmic_ring_get_stats(ring_, &st);
            uint8_t frame[31];
            put_u16_le(frame, 29);
            build_pong(frame + 2, pkt + kHdrSize, st);
            send(cfd, frame, sizeof(frame), MSG_NOSIGNAL);
        } else if (type == kTypeConfig) {
            apply_json_config(reinterpret_cast<const char *>(pkt + kHdrSize), static_cast<size_t>(plen - kHdrSize));
        } else if (type == kTypeBye) {
            break;
        }
    }
    close(cfd);
    mark_disconnected(addr);
}

void NetReceiver::disc_loop() {
    char hostname[128]{};
    gethostname(hostname, sizeof(hostname) - 1);
    if (hostname[0] == '\0') std::strcpy(hostname, "Linux PC");

    std::ostringstream oss;
    oss << "{\"app\":\"lowmic\",\"version\":1,\"host\":\"" << hostname
        << "\",\"udpPort\":" << udp_port_
        << ",\"tcpPort\":" << tcp_port_
        << ",\"webPort\":8443,\"sampleRate\":48000}";
    std::string reply = oss.str();

    char buf[256];
    while (running_.load()) {
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        ssize_t n = recvfrom(disc_fd_, buf, sizeof(buf) - 1, 0, reinterpret_cast<sockaddr *>(&src), &slen);
        if (n <= 0) {
            if (!running_.load()) break;
            continue;
        }
        buf[n] = '\0';
        if (std::strcmp(buf, "LOWMIC_DISCOVER_V1") == 0) {
            sendto(disc_fd_, reply.data(), reply.size(), 0, reinterpret_cast<sockaddr *>(&src), slen);
        }
    }
}

} // namespace lowmic

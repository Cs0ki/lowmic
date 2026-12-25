#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "../internal/audio/ringbuf.h"

namespace lowmic {

struct ReceiverStatus {
    bool        connected = false;
    std::string transport;
    std::string remote_addr;
    uint32_t    sample_rate = 48000;
    uint64_t    packets = 0;
};

class NetReceiver {
public:
    NetReceiver(lowmic_ring_t *ring, int udp_port = 8444, int tcp_port = 8445, int disc_port = 8446);
    ~NetReceiver();

    bool start(std::string &err_out);
    void stop();
    ReceiverStatus status() const;
    static std::string preferred_lan_ip();

private:
    lowmic_ring_t *ring_;
    int udp_port_;
    int tcp_port_;
    int disc_port_;

    int udp_fd_ = -1;
    int tcp_fd_ = -1;
    int disc_fd_ = -1;

    std::atomic<bool> running_{false};
    std::thread udp_thread_;
    std::thread tcp_thread_;
    std::thread disc_thread_;

    mutable std::mutex mu_;
    ReceiverStatus st_;
    int64_t last_seen_ns_ = 0;
    uint32_t last_udp_seq_ = 0;
    bool has_udp_seq_ = false;

    void udp_loop();
    void tcp_loop();
    void handle_tcp_client(int cfd, std::string addr);
    void disc_loop();
    void apply_json_config(const char *data, size_t len);
    void mark_active(const char *transport, const std::string &addr, uint32_t sr);
    void mark_disconnected(const std::string &addr);
};

} // namespace lowmic

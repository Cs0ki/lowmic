#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

#include "../internal/audio/ringbuf.h"

namespace lowmic {

struct MpvOptions {
    bool  show_video = true;
    bool  send_to_mic = true;
    bool  monitor_local = true;
    float volume = 0.70f; // 0.0 .. 2.0
};

struct MpvStatus {
    bool        running = false;
    bool        paused = false;
    double      time_pos = 0.0;
    double      duration = 0.0;
    std::string title;
    std::string error;
};

class MpvPlayer {
public:
    explicit MpvPlayer(lowmic_ring_t *ring, uint32_t sample_rate = 48000);
    ~MpvPlayer();

    bool has_mpv() const { return has_mpv_; }
    bool has_ytdlp() const { return !ytdlp_path_.empty(); }

    void play(const std::string &url_or_query, const MpvOptions &opts);
    void stop();
    void toggle_pause();
    void seek_relative(double seconds);
    void set_live_options(bool send_to_mic, bool monitor_local, float volume);
    MpvStatus status() const;

private:
    lowmic_ring_t *ring_;
    uint32_t       sample_rate_;
    bool           has_mpv_ = false;
    std::string    ytdlp_path_;

    std::atomic<bool>  running_{false};
    std::atomic<bool>  stop_req_{false};
    std::atomic<bool>  send_to_mic_{true};
    std::atomic<bool>  monitor_local_{true};
    std::atomic<float> volume_{0.70f};

    pid_t       mpv_pid_ = -1;
    std::string fifo_path_;
    std::string ipc_path_;
    uint32_t    sdl_dev_ = 0;

    std::thread audio_thread_;
    std::thread ipc_thread_;

    mutable std::mutex mu_;
    MpvStatus st_;

    void init_sdl_audio();
    void close_sdl_audio();
    void audio_pump_loop();
    void ipc_poll_loop();
    std::string ipc_command(const std::string &json_cmd);
    static std::string find_ytdlp();
    static bool command_exists(const char *cmd);
};

} // namespace lowmic

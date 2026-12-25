#include "mpv_player.h"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace lowmic {

namespace {

bool extract_json_string_field(const std::string &json, const char *key, std::string &out) {
    auto pos = json.find(key);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return false;
    pos = json.find('"', pos);
    if (pos == std::string::npos) return false;
    pos++;
    std::string res;
    for (size_t i = pos; i < json.size(); i++) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            res.push_back(json[++i]);
        } else if (json[i] == '"') {
            out = res;
            return true;
        } else {
            res.push_back(json[i]);
        }
    }
    return false;
}

bool extract_json_number_field(const std::string &json, const char *key, double &out) {
    auto pos = json.find(key);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return false;
    try {
        out = std::stod(json.substr(pos + 1));
        return true;
    } catch (...) {
        return false;
    }
}

bool extract_json_bool_field(const std::string &json, const char *key, bool &out) {
    auto pos = json.find(key);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos);
    if (pos == std::string::npos) return false;
    std::string sub = json.substr(pos + 1, 10);
    if (sub.find("true") != std::string::npos) { out = true; return true; }
    if (sub.find("false") != std::string::npos) { out = false; return true; }
    return false;
}

std::string executable_dir() {
    char buf[1024]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    std::string p(buf, static_cast<size_t>(n));
    auto slash = p.rfind('/');
    return (slash == std::string::npos) ? "." : p.substr(0, slash);
}

void unblock_fifo_reader(const std::string &fifo_path) {
    if (fifo_path.empty()) return;
    int wfd = open(fifo_path.c_str(), O_WRONLY | O_NONBLOCK);
    if (wfd >= 0) close(wfd);
}

std::string read_last_error_line(const std::string &log_path) {
    std::ifstream f(log_path);
    if (!f) return "";
    std::string line, best, last;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
        if (line.empty()) continue;
        last = line;
        if (line.find("ERROR") != std::string::npos || line.find("Error") != std::string::npos
            || line.find("Failed") != std::string::npos || line.find("failed") != std::string::npos
            || line.find("ytdl_hook") != std::string::npos) {
            best = line;
        }
    }
    return !best.empty() ? best : last;
}

bool starts_with_ci(const std::string &s, const char *prefix) {
    size_t n = std::strlen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; i++) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

} // namespace

MpvPlayer::MpvPlayer(lowmic_ring_t *ring, uint32_t sample_rate)
    : ring_(ring), sample_rate_(sample_rate ? sample_rate : 48000) {
    has_mpv_ = command_exists("mpv");
    ytdlp_path_ = find_ytdlp();
    init_sdl_audio();
}

MpvPlayer::~MpvPlayer() {
    stop();
    close_sdl_audio();
}

bool MpvPlayer::command_exists(const char *cmd) {
    const char *path = std::getenv("PATH");
    if (!path) return false;
    std::string p(path);
    size_t start = 0;
    while (start <= p.size()) {
        size_t end = p.find(':', start);
        std::string dir = (end == std::string::npos) ? p.substr(start) : p.substr(start, end - start);
        if (!dir.empty()) {
            std::string full = dir + "/" + cmd;
            if (access(full.c_str(), X_OK) == 0) return true;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

std::string MpvPlayer::find_ytdlp() {
    std::string exe_dir = executable_dir();
    std::vector<std::string> candidates = {
        exe_dir + "/bin/yt-dlp",
        "./bin/yt-dlp",
        "/usr/bin/yt-dlp",
        "/usr/local/bin/yt-dlp",
    };
    for (const auto &c : candidates) {
        if (access(c.c_str(), X_OK) == 0) return c;
    }
    if (command_exists("yt-dlp")) return "yt-dlp";
    return "";
}

void MpvPlayer::init_sdl_audio() {
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    }
    SDL_AudioSpec want{};
    want.freq = static_cast<int>(sample_rate_);
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 512;
    sdl_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
    if (sdl_dev_ != 0) {
        SDL_PauseAudioDevice(sdl_dev_, 0);
    }
}

void MpvPlayer::close_sdl_audio() {
    if (sdl_dev_ != 0) {
        SDL_CloseAudioDevice(sdl_dev_);
        sdl_dev_ = 0;
    }
}

void MpvPlayer::set_live_options(bool send_to_mic, bool monitor_local, float volume) {
    send_to_mic_.store(send_to_mic);
    monitor_local_.store(monitor_local);
    volume_.store(std::clamp(volume, 0.0f, 2.0f));
    if (ring_) {
        lowmic_ring_set_media_gain(ring_, volume_.load());
    }
    if (!monitor_local && sdl_dev_ != 0) {
        SDL_ClearQueuedAudio(sdl_dev_);
    }
}

MpvStatus MpvPlayer::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

void MpvPlayer::play(const std::string &url_or_query, const MpvOptions &opts) {
    if (url_or_query.empty()) return;
    if (!has_mpv_) {
        std::lock_guard<std::mutex> lk(mu_);
        st_.error = "mpv is not installed (sudo pacman -S mpv)";
        return;
    }

    stop();

    set_live_options(opts.send_to_mic, opts.monitor_local, opts.volume);

    std::string target = url_or_query;
    while (!target.empty() && (target.front() == ' ' || target.front() == '\t' || target.front() == '\r' || target.front() == '\n')) {
        target.erase(target.begin());
    }
    while (!target.empty() && (target.back() == ' ' || target.back() == '\t' || target.back() == '\r' || target.back() == '\n')) {
        target.pop_back();
    }
    if (target.empty()) return;

    // Auto-prepend https:// for schemeless YouTube links
    if (starts_with_ci(target, "youtube.com/") || starts_with_ci(target, "www.youtube.com/")
        || starts_with_ci(target, "m.youtube.com/") || starts_with_ci(target, "music.youtube.com/")
        || starts_with_ci(target, "youtu.be/")) {
        target = "https://" + target;
    }

    bool is_url = target.find("://") != std::string::npos || target.rfind("ytdl://", 0) == 0;
    bool is_path = (!target.empty() && (target[0] == '/' || target[0] == '.' || target[0] == '~'));
    if (!is_url && !is_path) {
        target = "ytdl://ytsearch1:" + target;
    }

    static std::atomic<int> counter{0};
    int id = counter.fetch_add(1);
    pid_t self = getpid();
    fifo_path_ = "/tmp/lowmic-mpv-" + std::to_string(self) + "-" + std::to_string(id) + ".pcm";
    ipc_path_ = "/tmp/lowmic-mpv-" + std::to_string(self) + "-" + std::to_string(id) + ".sock";
    std::string log_path = "/tmp/lowmic-mpv-" + std::to_string(self) + ".log";

    unlink(fifo_path_.c_str());
    unlink(ipc_path_.c_str());
    unlink(log_path.c_str());
    if (mkfifo(fifo_path_.c_str(), 0600) != 0) {
        std::lock_guard<std::mutex> lk(mu_);
        st_.error = "Failed to create audio FIFO for mpv";
        return;
    }

    stop_req_.store(false);
    running_.store(true);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_ = MpvStatus{};
        st_.running = true;
        st_.title = "Loading YouTube via mpv...";
    }

    // Start FIFO reader BEFORE spawning mpv so the read end is ready when mpv opens the FIFO
    audio_thread_ = std::thread(&MpvPlayer::audio_pump_loop, this);

    std::string exe_dir = executable_dir();

    pid_t pid = fork();
    if (pid < 0) {
        stop_req_.store(true);
        running_.store(false);
        unblock_fifo_reader(fifo_path_);
        if (audio_thread_.joinable()) audio_thread_.join();
        unlink(fifo_path_.c_str());
        std::lock_guard<std::mutex> lk(mu_);
        st_.running = false;
        st_.error = "fork() failed for mpv";
        return;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        int logfd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            close(logfd);
        }

        // Prepend bundled bin/ (contains yt-dlp + deno JS runtime) to PATH
        const char *old_path = std::getenv("PATH");
        std::string new_path = exe_dir + "/bin:./bin";
        if (old_path && old_path[0] != '\0') {
            new_path += ":";
            new_path += old_path;
        }
        setenv("PATH", new_path.c_str(), 1);

        std::vector<std::string> args = {
            "mpv",
            "--no-terminal",
            "--ao=pcm",
            "--ao-pcm-file=" + fifo_path_,
            "--ao-pcm-waveheader=no",
            "--ao-pcm-append=no",
            "--audio-channels=mono",
            "--audio-samplerate=" + std::to_string(sample_rate_),
            "--audio-format=float",
            "--input-ipc-server=" + ipc_path_,
            "--ytdl=yes",
            "--ytdl-raw-options=no-playlist=",
            "--cache=yes",
            "--demuxer-max-bytes=32MiB",
        };
        if (!ytdlp_path_.empty()) {
            args.push_back("--script-opts=ytdl_hook-ytdl_path=" + ytdlp_path_);
        }
        if (opts.show_video) {
            args.push_back("--hwdec=auto");
            args.push_back("--ytdl-format=bestvideo[height<=720][vcodec!=av01]+bestaudio/best[height<=720]/best");
            args.push_back("--force-window=yes");
            args.push_back("--title=LowMic YouTube Player");
        } else {
            args.push_back("--ytdl-format=bestaudio/best");
            args.push_back("--no-video");
        }
        args.push_back("--");
        args.push_back(target);

        std::vector<char *> cargs;
        cargs.reserve(args.size() + 1);
        for (auto &a : args) cargs.push_back(const_cast<char *>(a.c_str()));
        cargs.push_back(nullptr);
        execvp("mpv", cargs.data());
        _exit(127);
    }

    mpv_pid_ = pid;
    ipc_thread_ = std::thread(&MpvPlayer::ipc_poll_loop, this);
}

void MpvPlayer::audio_pump_loop() {
    int fd = open(fifo_path_.c_str(), O_RDONLY);
    if (fd < 0 || stop_req_.load()) {
        if (fd >= 0) close(fd);
        running_.store(false);
        return;
    }

#ifdef F_SETPIPE_SZ
    fcntl(fd, F_SETPIPE_SZ, 16384);
#endif

    constexpr size_t kChunkFrames = 512; // 10.67ms @ 48kHz
    std::vector<float> buf(kChunkFrames);
    std::vector<float> mon(kChunkFrames);

    using clock = std::chrono::steady_clock;
    auto next_tick = clock::now();
    const auto chunk_dur = std::chrono::microseconds(
        static_cast<int64_t>(static_cast<double>(kChunkFrames) * 1000000.0 / static_cast<double>(sample_rate_)));

    uint8_t *raw = reinterpret_cast<uint8_t *>(buf.data());
    const size_t chunk_bytes = kChunkFrames * sizeof(float);

    while (!stop_req_.load()) {
        size_t got = 0;
        bool eof = false;
        while (got < chunk_bytes && !stop_req_.load()) {
            ssize_t r = read(fd, raw + got, chunk_bytes - got);
            if (r > 0) {
                got += static_cast<size_t>(r);
            } else if (r == 0) {
                eof = true;
                break;
            } else {
                if (errno == EINTR) continue;
                eof = true;
                break;
            }
        }
        if (got < sizeof(float)) {
            if (eof) break;
            continue;
        }

        size_t frames = got / sizeof(float);

        auto now = clock::now();
        if (now > next_tick + std::chrono::milliseconds(150)) {
            next_tick = now;
        }
        next_tick += chunk_dur;
        if (next_tick > now) {
            std::this_thread::sleep_until(next_tick);
        }

        float vol = volume_.load();
        if (send_to_mic_.load() && ring_) {
            lowmic_ring_set_media_gain(ring_, vol);
            lowmic_ring_push_media_f32(ring_, buf.data(), frames);
        }

        if (monitor_local_.load() && sdl_dev_ != 0) {
            if (SDL_GetQueuedAudioSize(sdl_dev_) < static_cast<Uint32>(sample_rate_ * sizeof(float) / 6)) {
                for (size_t i = 0; i < frames; i++) {
                    mon[i] = std::clamp(buf[i] * vol, -0.95f, 0.95f);
                }
                SDL_QueueAudio(sdl_dev_, mon.data(), static_cast<Uint32>(frames * sizeof(float)));
            }
        }
    }

    close(fd);
    running_.store(false);
    {
        std::lock_guard<std::mutex> lk(mu_);
        st_.running = false;
        st_.paused = false;
    }
}

void MpvPlayer::ipc_poll_loop() {
    std::string log_path = "/tmp/lowmic-mpv-" + std::to_string(getpid()) + ".log";

    while (!stop_req_.load() && running_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        if (stop_req_.load() || !running_.load()) break;

        if (mpv_pid_ > 0) {
            int status = 0;
            pid_t r = waitpid(mpv_pid_, &status, WNOHANG);
            if (r == mpv_pid_) {
                mpv_pid_ = -1;
                running_.store(false);
                stop_req_.store(true);
                unblock_fifo_reader(fifo_path_);
                std::lock_guard<std::mutex> lk(mu_);
                st_.running = false;
                if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
                    std::string detail = read_last_error_line(log_path);
                    if (!detail.empty()) {
                        st_.error = "mpv: " + detail;
                    } else {
                        st_.error = "mpv exited with code " + std::to_string(WEXITSTATUS(status));
                    }
                }
                break;
            }
        }

        std::string r_title = ipc_command("{\"command\":[\"get_property\",\"media-title\"]}\n");
        std::string r_pos   = ipc_command("{\"command\":[\"get_property\",\"time-pos\"]}\n");
        std::string r_dur   = ipc_command("{\"command\":[\"get_property\",\"duration\"]}\n");
        std::string r_pause = ipc_command("{\"command\":[\"get_property\",\"pause\"]}\n");

        std::lock_guard<std::mutex> lk(mu_);
        std::string t;
        if (extract_json_string_field(r_title, "\"data\"", t) && !t.empty()) {
            st_.title = t;
        }
        double d = 0;
        if (extract_json_number_field(r_pos, "\"data\"", d)) st_.time_pos = d;
        if (extract_json_number_field(r_dur, "\"data\"", d)) st_.duration = d;
        bool p = false;
        if (extract_json_bool_field(r_pause, "\"data\"", p)) st_.paused = p;
    }
}

std::string MpvPlayer::ipc_command(const std::string &json_cmd) {
    if (ipc_path_.empty()) return "";
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return "";

    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 250000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, ipc_path_.c_str(), sizeof(addr.sun_path) - 1);
    if (connect(s, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        close(s);
        return "";
    }
    (void)send(s, json_cmd.data(), json_cmd.size(), MSG_NOSIGNAL);

    std::string acc;
    char buf[1024];
    for (int tries = 0; tries < 6; tries++) {
        ssize_t n = recv(s, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        acc.append(buf, static_cast<size_t>(n));
        size_t start = 0;
        while (start < acc.size()) {
            size_t nl = acc.find('\n', start);
            if (nl == std::string::npos) break;
            std::string line = acc.substr(start, nl - start);
            if (line.find("\"error\"") != std::string::npos) {
                close(s);
                return line;
            }
            start = nl + 1;
        }
    }
    close(s);
    return acc;
}

void MpvPlayer::toggle_pause() {
    if (!running_.load()) return;
    ipc_command("{\"command\":[\"cycle\",\"pause\"]}\n");
    if (sdl_dev_ != 0) SDL_ClearQueuedAudio(sdl_dev_);
    if (ring_) lowmic_ring_clear_media(ring_);
}

void MpvPlayer::seek_relative(double seconds) {
    if (!running_.load()) return;
    char cmd[128];
    std::snprintf(cmd, sizeof(cmd), "{\"command\":[\"seek\",%.1f,\"relative\"]}\n", seconds);
    ipc_command(cmd);
    if (sdl_dev_ != 0) SDL_ClearQueuedAudio(sdl_dev_);
    if (ring_) lowmic_ring_clear_media(ring_);
}

void MpvPlayer::stop() {
    bool had_session = running_.exchange(false) || mpv_pid_ > 0 || audio_thread_.joinable() || ipc_thread_.joinable();
    stop_req_.store(true);
    if (!had_session) return;

    if (!ipc_path_.empty()) {
        ipc_command("{\"command\":[\"quit\"]}\n");
    }
    if (mpv_pid_ > 0) {
        kill(mpv_pid_, SIGTERM);
    }

    unblock_fifo_reader(fifo_path_);

    if (audio_thread_.joinable()) audio_thread_.join();
    if (ipc_thread_.joinable()) ipc_thread_.join();

    if (mpv_pid_ > 0) {
        int status = 0;
        if (waitpid(mpv_pid_, &status, WNOHANG) == 0) {
            usleep(50000);
            if (waitpid(mpv_pid_, &status, WNOHANG) == 0) {
                kill(mpv_pid_, SIGKILL);
                waitpid(mpv_pid_, &status, 0);
            }
        }
        mpv_pid_ = -1;
    }

    if (!fifo_path_.empty()) { unlink(fifo_path_.c_str()); fifo_path_.clear(); }
    if (!ipc_path_.empty()) { unlink(ipc_path_.c_str()); ipc_path_.clear(); }

    if (ring_) lowmic_ring_clear_media(ring_);
    if (sdl_dev_ != 0) SDL_ClearQueuedAudio(sdl_dev_);

    std::lock_guard<std::mutex> lk(mu_);
    st_.running = false;
    st_.paused = false;
    st_.time_pos = 0.0;
    st_.duration = 0.0;
}

} // namespace lowmic

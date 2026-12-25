#include "tts.h"

#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace lowmic {

namespace {

constexpr float kPi = 3.14159265358979323846f;

const char *kDectalkVoiceTags[9] = {
    "[:np]", // Paul
    "[:nb]", // Betty
    "[:nh]", // Harry
    "[:nf]", // Frank
    "[:nd]", // Dennis
    "[:nk]", // Kit
    "[:nu]", // Ursula
    "[:nr]", // Rita
    "[:nw]", // Wendy
};

std::string executable_dir() {
    char buf[1024]{};
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return ".";
    std::string p(buf, static_cast<size_t>(n));
    auto slash = p.rfind('/');
    return (slash == std::string::npos) ? "." : p.substr(0, slash);
}

struct Formant {
    float f1, f2, f3;
    float b1, b2, b3;
    float voiced;
    float noise;
    float dur_ms;
    float amp;
};

struct BiquadBandpass {
    float a1 = 0, a2 = 0, b0 = 0;
    float y1 = 0, y2 = 0;

    void set(float freq, float bw, float sr) {
        if (freq < 60.0f) freq = 60.0f;
        if (freq > sr * 0.45f) freq = sr * 0.45f;
        float r = std::exp(-kPi * bw / sr);
        a1 = -2.0f * r * std::cos(2.0f * kPi * freq / sr);
        a2 = r * r;
        b0 = (1.0f - r) * std::sqrt(1.0f - 2.0f * r * std::cos(2.0f * kPi * freq / sr) + r * r);
    }

    float process(float x) {
        float y = b0 * x - a1 * y1 - a2 * y2;
        y2 = y1;
        y1 = y;
        return y;
    }
};

Formant phoneme_formant(const std::string &ph) {
    if (ph == "AA") return {730, 1090, 2440, 80, 110, 140, 1.0f, 0.00f, 115, 0.90f};
    if (ph == "AE") return {660, 1720, 2410, 75, 100, 140, 1.0f, 0.00f, 110, 0.88f};
    if (ph == "EH") return {530, 1840, 2480, 70, 100, 140, 1.0f, 0.00f, 95,  0.86f};
    if (ph == "IY") return {270, 2290, 3010, 60, 90,  150, 1.0f, 0.00f, 115, 0.85f};
    if (ph == "IH") return {390, 1990, 2550, 65, 95,  140, 1.0f, 0.00f, 85,  0.84f};
    if (ph == "OW") return {460, 840,  2410, 75, 100, 140, 1.0f, 0.00f, 115, 0.88f};
    if (ph == "UW") return {300, 870,  2240, 65, 95,  140, 1.0f, 0.00f, 115, 0.86f};
    if (ph == "AH") return {580, 1250, 2450, 80, 110, 140, 1.0f, 0.00f, 85,  0.84f};
    if (ph == "ER") return {490, 1350, 1690, 70, 100, 130, 1.0f, 0.00f, 105, 0.85f};
    if (ph == "L")  return {360, 1050, 2500, 80, 110, 160, 0.90f, 0.02f, 70, 0.65f};
    if (ph == "R")  return {420, 1250, 1600, 80, 110, 150, 0.90f, 0.02f, 70, 0.65f};
    if (ph == "W")  return {300, 650,  2200, 75, 100, 150, 0.90f, 0.01f, 70, 0.65f};
    if (ph == "Y")  return {280, 2200, 2900, 70, 100, 150, 0.90f, 0.01f, 65, 0.65f};
    if (ph == "M")  return {260, 950,  2200, 90, 140, 200, 0.85f, 0.00f, 72, 0.55f};
    if (ph == "N")  return {270, 1450, 2400, 90, 140, 200, 0.85f, 0.00f, 68, 0.55f};
    if (ph == "NG") return {280, 1850, 2450, 90, 140, 200, 0.85f, 0.00f, 75, 0.52f};
    if (ph == "S")  return {1200, 4200, 5600, 400, 650, 800, 0.00f, 1.00f, 82, 0.52f};
    if (ph == "Z")  return {300,  3800, 5200, 150, 600, 800, 0.45f, 0.70f, 78, 0.55f};
    if (ph == "SH") return {1000, 2600, 3800, 350, 500, 700, 0.00f, 1.00f, 88, 0.55f};
    if (ph == "F")  return {900,  2400, 4500, 450, 700, 900, 0.00f, 0.85f, 75, 0.42f};
    if (ph == "V")  return {300,  2100, 4200, 150, 600, 800, 0.50f, 0.55f, 70, 0.50f};
    if (ph == "TH") return {800,  2200, 4200, 450, 700, 900, 0.00f, 0.75f, 75, 0.38f};
    if (ph == "HH") return {600,  1500, 2600, 300, 450, 600, 0.00f, 0.80f, 65, 0.42f};
    if (ph == "P")  return {500,  1200, 2400, 300, 450, 600, 0.00f, 0.90f, 45, 0.48f};
    if (ph == "B")  return {260,  1000, 2200, 140, 300, 500, 0.55f, 0.40f, 48, 0.58f};
    if (ph == "T")  return {800,  3200, 4800, 350, 550, 700, 0.00f, 1.00f, 44, 0.52f};
    if (ph == "D")  return {300,  1900, 3200, 150, 350, 500, 0.55f, 0.45f, 48, 0.58f};
    if (ph == "K")  return {700,  2200, 3400, 300, 450, 650, 0.00f, 0.95f, 48, 0.52f};
    if (ph == "G")  return {280,  1900, 2900, 150, 350, 500, 0.55f, 0.40f, 50, 0.58f};
    if (ph == "CH") return {900,  2700, 4000, 350, 500, 700, 0.00f, 1.00f, 70, 0.55f};
    if (ph == "JH") return {300,  2400, 3600, 150, 450, 650, 0.50f, 0.70f, 70, 0.56f};
    if (ph == "PA") return {500, 1500, 2500, 100, 100, 100, 0.0f, 0.0f, 190, 0.0f};
    return {500, 1500, 2500, 100, 100, 100, 0.0f, 0.0f, 55, 0.0f};
}

std::vector<std::string> text_to_phonemes(const std::string &raw) {
    static const char *kDigits[10] = {
        " zero ", " one ", " two ", " three ", " four ",
        " five ", " six ", " seven ", " eight ", " nine "
    };
    std::string s;
    for (char ch : raw) {
        if (ch >= '0' && ch <= '9') s += kDigits[ch - '0'];
        else s += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    std::vector<std::string> ph;
    size_t n = s.size();
    for (size_t i = 0; i < n; ) {
        char c = s[i];
        char next = (i + 1 < n) ? s[i + 1] : '\0';
        if (c == ' ' || c == '\t' || c == '\n') {
            if (!ph.empty() && ph.back() != "SP" && ph.back() != "PA") ph.push_back("SP");
            i++; continue;
        }
        if (c == '.' || c == '!' || c == '?' || c == ',' || c == ';') { ph.push_back("PA"); i++; continue; }
        if (!std::isalpha(static_cast<unsigned char>(c))) { i++; continue; }
        if (c == 's' && next == 'h') { ph.push_back("SH"); i += 2; continue; }
        if (c == 'c' && next == 'h') { ph.push_back("CH"); i += 2; continue; }
        if (c == 't' && next == 'h') { ph.push_back("TH"); i += 2; continue; }
        if (c == 'p' && next == 'h') { ph.push_back("F");  i += 2; continue; }
        if (c == 'n' && next == 'g') { ph.push_back("NG"); i += 2; continue; }
        if (c == 'e' && (next == 'e' || next == 'a')) { ph.push_back("IY"); i += 2; continue; }
        if (c == 'o' && next == 'o') { ph.push_back("UW"); i += 2; continue; }
        switch (c) {
            case 'a': ph.push_back("AE"); break; case 'b': ph.push_back("B"); break;
            case 'c': ph.push_back("K");  break; case 'd': ph.push_back("D"); break;
            case 'e': ph.push_back("EH"); break; case 'f': ph.push_back("F"); break;
            case 'g': ph.push_back("G");  break; case 'h': ph.push_back("HH"); break;
            case 'i': ph.push_back("IH"); break; case 'j': ph.push_back("JH"); break;
            case 'k': ph.push_back("K");  break; case 'l': ph.push_back("L"); break;
            case 'm': ph.push_back("M");  break; case 'n': ph.push_back("N"); break;
            case 'o': ph.push_back("OW"); break; case 'p': ph.push_back("P"); break;
            case 'q': ph.push_back("K");  break; case 'r': ph.push_back("R"); break;
            case 's': ph.push_back("S");  break; case 't': ph.push_back("T"); break;
            case 'u': ph.push_back("AH"); break; case 'v': ph.push_back("V"); break;
            case 'w': ph.push_back("W");  break; case 'x': ph.push_back("K"); ph.push_back("S"); break;
            case 'y': ph.push_back("IY"); break; case 'z': ph.push_back("Z"); break;
            default: break;
        }
        i++;
    }
    return ph;
}

} // namespace

TtsEngine::TtsEngine(lowmic_ring_t *ring, uint32_t sample_rate)
    : ring_(ring), sample_rate_(sample_rate ? sample_rate : 48000) {
    dectalk_dir_ = find_dectalk_dir();
    has_espeak_ng_ = command_exists("espeak-ng");
    has_espeak_ = command_exists("espeak");
    has_flite_ = command_exists("flite");
    init_local_monitor();
}

TtsEngine::~TtsEngine() {
    stop();
    if (worker_.joinable()) worker_.join();
    close_local_monitor();
}

std::string TtsEngine::find_dectalk_dir() {
    std::string exe_dir = executable_dir();
    std::vector<std::string> candidates = {
        exe_dir + "/gui/third_party/dectalk/dist",
        "./gui/third_party/dectalk/dist",
        exe_dir + "/dectalk",
        "/opt/dectalk",
    };
    for (const auto &d : candidates) {
        std::string say_bin = d + "/say";
        std::string conf = d + "/DECtalk.conf";
        if (access(say_bin.c_str(), X_OK) == 0 && access(conf.c_str(), R_OK) == 0) {
            return d;
        }
    }
    return "";
}

void TtsEngine::init_local_monitor() {
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    }
    SDL_AudioSpec want{};
    want.freq = static_cast<int>(sample_rate_);
    want.format = AUDIO_F32SYS;
    want.channels = 1;
    want.samples = 512;
    sdl_audio_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
    if (sdl_audio_dev_ != 0) {
        SDL_PauseAudioDevice(sdl_audio_dev_, 0);
    }
}

void TtsEngine::close_local_monitor() {
    if (sdl_audio_dev_ != 0) {
        SDL_CloseAudioDevice(sdl_audio_dev_);
        sdl_audio_dev_ = 0;
    }
}

bool TtsEngine::command_exists(const char *cmd) {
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

std::string TtsEngine::active_backend_name(TtsBackend req) const {
    if (req == TtsBackend::Auto) {
        if (has_dectalk()) return "DECtalk (auto)";
        if (has_espeak_ng_) return "espeak-ng (auto)";
        if (has_espeak_) return "espeak (auto)";
        if (has_flite_) return "flite (auto)";
        return "Built-in Formant Synth (auto)";
    }
    switch (req) {
        case TtsBackend::DECtalk:  return has_dectalk() ? "DECtalk" : "DECtalk (not built -> fallback)";
        case TtsBackend::EspeakNg: return has_espeak_ng_ ? "espeak-ng" : "espeak-ng (not installed -> fallback)";
        case TtsBackend::Espeak:   return has_espeak_ ? "espeak" : "espeak (not installed -> fallback)";
        case TtsBackend::Flite:    return has_flite_ ? "flite" : "flite (not installed -> fallback)";
        default:                   return "Built-in Formant Synth";
    }
}

bool TtsEngine::is_speaking() const {
    if (speaking_.load()) return true;
    if (ring_ && lowmic_ring_tts_queued(ring_) > 0) return true;
    if (sdl_audio_dev_ != 0 && SDL_GetQueuedAudioSize(sdl_audio_dev_) > 0) return true;
    return false;
}

std::string TtsEngine::last_error() const {
    return last_err_;
}

void TtsEngine::stop() {
    cancel_.store(true);
    if (ring_) lowmic_ring_clear_tts(ring_);
    if (sdl_audio_dev_ != 0) SDL_ClearQueuedAudio(sdl_audio_dev_);
    if (worker_.joinable()) worker_.join();
    speaking_.store(false);
}

void TtsEngine::speak(const std::string &text, const TtsOptions &opts) {
    if (text.empty()) return;
    stop();
    cancel_.store(false);
    speaking_.store(true);
    last_err_.clear();

    worker_ = std::thread([this, text, opts]() {
        std::string err;
        std::vector<float> pcm = synthesize(text, opts, err);
        if (!err.empty()) last_err_ = err;
        if (pcm.empty() || cancel_.load()) {
            speaking_.store(false);
            return;
        }

        if (ring_) lowmic_ring_set_tts_gain(ring_, opts.volume);

        if (opts.monitor_local && sdl_audio_dev_ != 0) {
            std::vector<float> mon(pcm.size());
            for (size_t i = 0; i < pcm.size(); i++) {
                mon[i] = std::clamp(pcm[i] * opts.volume, -0.95f, 0.95f);
            }
            SDL_QueueAudio(sdl_audio_dev_, mon.data(), static_cast<Uint32>(mon.size() * sizeof(float)));
        }

        if (opts.send_to_mic && ring_) {
            size_t offset = 0;
            while (offset < pcm.size() && !cancel_.load()) {
                size_t pushed = lowmic_ring_push_tts_f32(ring_, pcm.data() + offset, pcm.size() - offset);
                if (pushed == 0) usleep(10000);
                else offset += pushed;
            }
        }
        speaking_.store(false);
    });
}

std::vector<float> TtsEngine::synthesize(const std::string &text, const TtsOptions &opts, std::string &err_out) {
    TtsBackend target = opts.backend;
    if (target == TtsBackend::Auto) {
        if (has_dectalk()) target = TtsBackend::DECtalk;
        else if (has_espeak_ng_) target = TtsBackend::EspeakNg;
        else if (has_espeak_) target = TtsBackend::Espeak;
        else if (has_flite_) target = TtsBackend::Flite;
        else target = TtsBackend::BuiltInSynth;
    }

    if (target == TtsBackend::DECtalk && has_dectalk()) {
        auto out = synth_dectalk(text, opts, err_out);
        if (!out.empty()) return out;
    }

    int espeak_pitch = std::clamp(static_cast<int>(50.0f * opts.pitch_scale), 10, 99);
    std::string speed_str = std::to_string(std::clamp(opts.speed_wpm, 80, 350));
    std::string pitch_str = std::to_string(espeak_pitch);
    std::string voice = opts.voice.empty() ? "en" : opts.voice;

    if (target == TtsBackend::EspeakNg && has_espeak_ng_) {
        auto out = synth_external_wav({"espeak-ng", "--stdout", "-v", voice, "-s", speed_str, "-p", pitch_str, "--", text}, err_out);
        if (!out.empty()) return out;
    } else if (target == TtsBackend::Espeak && has_espeak_) {
        auto out = synth_external_wav({"espeak", "--stdout", "-v", voice, "-s", speed_str, "-p", pitch_str, "--", text}, err_out);
        if (!out.empty()) return out;
    } else if (target == TtsBackend::Flite && has_flite_) {
        auto out = synth_external_wav({"flite", "-t", text, "-o", "/dev/stdout"}, err_out);
        if (!out.empty()) return out;
    }

    return synth_builtin_formant(text, opts);
}

std::vector<float> TtsEngine::synth_dectalk(const std::string &text, const TtsOptions &opts, std::string &err_out) {
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        err_out = "pipe() failed";
        return {};
    }

    int vidx = std::clamp(opts.dectalk_voice, 0, 8);
    int rate = std::clamp(opts.speed_wpm, 75, 600);
    std::string pre = kDectalkVoiceTags[vidx];
    if (opts.dectalk_phonemes) {
        pre += " [:phone on]";
    }
    if (std::fabs(opts.pitch_scale - 1.0f) > 0.03f) {
        int ap = std::clamp(static_cast<int>(122.0f * opts.pitch_scale), 50, 350);
        pre += " [:dv ap " + std::to_string(ap) + "]";
    }

    std::string say_path = dectalk_dir_ + "/say";
    std::string lib_path = dectalk_dir_ + "/lib";
    std::string rate_str = std::to_string(rate);

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        err_out = "fork() failed for DECtalk";
        return {};
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        // DECtalk loads DECtalk.conf and dic/*.dic relative to CWD
        if (chdir(dectalk_dir_.c_str()) != 0) _exit(126);
        setenv("LD_LIBRARY_PATH", lib_path.c_str(), 1);

        const char *argv[] = {
            say_path.c_str(),
            "-fo", "stdout:raw",
            "-e", "1",
            "-r", rate_str.c_str(),
            "-pre", pre.c_str(),
            "-a", text.c_str(),
            nullptr
        };
        execv(say_path.c_str(), const_cast<char *const *>(argv));
        _exit(127);
    }

    close(pipefd[1]);
    std::vector<uint8_t> raw;
    raw.reserve(65536);
    uint8_t buf[8192];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        if (cancel_.load()) break;
        raw.insert(raw.end(), buf, buf + n);
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);

    if (raw.size() < 4) {
        err_out = "DECtalk produced no audio";
        return {};
    }
    // DECtalk -e 1 outputs 16-bit signed LE mono PCM at 11025 Hz
    return resample_i16_mono(raw.data(), raw.size(), 11025, sample_rate_);
}

std::vector<float> TtsEngine::resample_i16_mono(const uint8_t *raw, size_t bytes, uint32_t src_rate, uint32_t dst_rate) {
    size_t src_frames = bytes / 2;
    if (src_frames < 2) return {};

    std::vector<float> mono(src_frames);
    for (size_t i = 0; i < src_frames; i++) {
        int16_t s = static_cast<int16_t>(raw[i * 2] | (raw[i * 2 + 1] << 8));
        mono[i] = static_cast<float>(s) / 32768.0f;
    }

    if (src_rate == dst_rate) return mono;

    double ratio = static_cast<double>(src_rate) / static_cast<double>(dst_rate);
    size_t dst_frames = static_cast<size_t>(static_cast<double>(src_frames) / ratio);
    std::vector<float> out(dst_frames);
    for (size_t i = 0; i < dst_frames; i++) {
        double p = static_cast<double>(i) * ratio;
        size_t idx = static_cast<size_t>(p);
        double frac = p - static_cast<double>(idx);
        float s0 = mono[idx];
        float s1 = (idx + 1 < src_frames) ? mono[idx + 1] : s0;
        out[i] = s0 + (s1 - s0) * static_cast<float>(frac);
    }
    return out;
}

std::vector<float> TtsEngine::synth_external_wav(const std::vector<std::string> &argv, std::string &err_out) {
    int pipefd[2];
    if (pipe(pipefd) != 0) { err_out = "pipe() failed"; return {}; }
    pid_t pid = fork();
    if (pid < 0) { close(pipefd[0]); close(pipefd[1]); err_out = "fork() failed"; return {}; }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        std::vector<char *> cargs;
        for (const auto &a : argv) cargs.push_back(const_cast<char *>(a.c_str()));
        cargs.push_back(nullptr);
        execvp(cargs[0], cargs.data());
        _exit(127);
    }
    close(pipefd[1]);
    std::vector<uint8_t> raw;
    uint8_t buf[8192];
    ssize_t n;
    while ((n = read(pipefd[0], buf, sizeof(buf))) > 0) {
        if (cancel_.load()) break;
        raw.insert(raw.end(), buf, buf + n);
    }
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);

    std::vector<float> pcm;
    if (!parse_wav_to_f32(raw, sample_rate_, pcm)) {
        err_out = "Failed to parse WAV from TTS command";
        return {};
    }
    return pcm;
}

bool TtsEngine::parse_wav_to_f32(const std::vector<uint8_t> &wav, uint32_t target_rate, std::vector<float> &out) {
    if (wav.size() < 44 || std::memcmp(wav.data(), "RIFF", 4) != 0 || std::memcmp(wav.data() + 8, "WAVE", 4) != 0) {
        return false;
    }
    uint16_t channels = 1;
    uint32_t src_rate = 22050;
    uint16_t bits = 16;
    const uint8_t *data_ptr = nullptr;
    size_t data_bytes = 0;
    size_t pos = 12;
    while (pos + 8 <= wav.size()) {
        uint32_t chunk_sz = static_cast<uint32_t>(wav[pos + 4])
                          | (static_cast<uint32_t>(wav[pos + 5]) << 8)
                          | (static_cast<uint32_t>(wav[pos + 6]) << 16)
                          | (static_cast<uint32_t>(wav[pos + 7]) << 24);
        if (std::memcmp(wav.data() + pos, "fmt ", 4) == 0 && pos + 24 <= wav.size()) {
            channels = static_cast<uint16_t>(wav[pos + 10] | (wav[pos + 11] << 8));
            src_rate = static_cast<uint32_t>(wav[pos + 12])
                     | (static_cast<uint32_t>(wav[pos + 13]) << 8)
                     | (static_cast<uint32_t>(wav[pos + 14]) << 16)
                     | (static_cast<uint32_t>(wav[pos + 15]) << 24);
            bits = static_cast<uint16_t>(wav[pos + 22] | (wav[pos + 23] << 8));
        } else if (std::memcmp(wav.data() + pos, "data", 4) == 0) {
            data_ptr = wav.data() + pos + 8;
            size_t rem = wav.size() - (pos + 8);
            data_bytes = (chunk_sz == 0 || chunk_sz > rem) ? rem : chunk_sz;
            break;
        }
        size_t adv = 8 + chunk_sz + (chunk_sz & 1);
        if (adv == 0 || pos + adv > wav.size()) break;
        pos += adv;
    }
    if (!data_ptr || data_bytes < 2 || bits != 16 || channels == 0 || src_rate == 0) return false;
    if (channels == 1) {
        out = resample_i16_mono(data_ptr, data_bytes, src_rate, target_rate);
        return !out.empty();
    }
    size_t src_frames = data_bytes / (2 * channels);
    std::vector<uint8_t> mono_bytes(src_frames * 2);
    for (size_t i = 0; i < src_frames; i++) {
        int sum = 0;
        for (uint16_t c = 0; c < channels; c++) {
            size_t off = (i * channels + c) * 2;
            sum += static_cast<int16_t>(data_ptr[off] | (data_ptr[off + 1] << 8));
        }
        int16_t m = static_cast<int16_t>(sum / channels);
        mono_bytes[i * 2] = static_cast<uint8_t>(m & 0xFF);
        mono_bytes[i * 2 + 1] = static_cast<uint8_t>((m >> 8) & 0xFF);
    }
    out = resample_i16_mono(mono_bytes.data(), mono_bytes.size(), src_rate, target_rate);
    return !out.empty();
}

std::vector<float> TtsEngine::synth_builtin_formant(const std::string &text, const TtsOptions &opts) {
    auto phonemes = text_to_phonemes(text);
    if (phonemes.empty()) return {};
    float sr = static_cast<float>(sample_rate_);
    float speed_scale = 165.0f / static_cast<float>(std::clamp(opts.speed_wpm, 80, 320));
    float base_f0 = 128.0f * std::clamp(opts.pitch_scale, 0.5f, 2.0f);
    std::vector<float> out;
    BiquadBandpass r1, r2, r3;
    float phase = 0.0f;
    uint32_t rng = 0x12345678u;
    auto next_noise = [&rng]() -> float {
        rng = rng * 1664525u + 1013904223u;
        return (static_cast<float>(rng >> 9) / 4194304.0f) - 1.0f;
    };
    Formant prev = phoneme_formant("SP");
    for (size_t idx = 0; idx < phonemes.size(); idx++) {
        Formant cur = phoneme_formant(phonemes[idx]);
        size_t n_samples = std::max<size_t>(64, static_cast<size_t>((cur.dur_ms * speed_scale * 0.001f) * sr));
        float f0 = base_f0 * (1.06f - 0.16f * (static_cast<float>(idx) / static_cast<float>(std::max<size_t>(1, phonemes.size()))));
        size_t trans = std::min<size_t>(n_samples / 3, static_cast<size_t>(0.018f * sr));
        for (size_t i = 0; i < n_samples; i++) {
            float t = (trans > 0 && i < trans) ? (static_cast<float>(i) / static_cast<float>(trans)) : 1.0f;
            if ((i & 31) == 0) {
                r1.set(prev.f1 + (cur.f1 - prev.f1) * t, prev.b1 + (cur.b1 - prev.b1) * t, sr);
                r2.set(prev.f2 + (cur.f2 - prev.f2) * t, prev.b2 + (cur.b2 - prev.b2) * t, sr);
                r3.set(prev.f3 + (cur.f3 - prev.f3) * t, prev.b3 + (cur.b3 - prev.b3) * t, sr);
            }
            phase += f0 / sr;
            if (phase >= 1.0f) phase -= 1.0f;
            float glottal = (phase < 0.40f) ? 0.5f * (1.0f - std::cos(kPi * phase / 0.40f))
                                            : ((phase < 0.56f) ? std::cos(kPi * (phase - 0.40f) / 0.32f) : 0.0f);
            glottal = glottal * 2.0f - 0.45f;
            float src = glottal * cur.voiced + next_noise() * cur.noise * 0.65f;
            float y = r1.process(src) * 0.55f + r2.process(src) * 0.32f + r3.process(src) * 0.18f;
            out.push_back(std::tanh(y * cur.amp * 1.4f) * 0.72f);
        }
        prev = cur;
    }
    out.resize(out.size() + static_cast<size_t>(0.08f * sr), 0.0f);
    return out;
}

} // namespace lowmic

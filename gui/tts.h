#pragma once

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "../internal/audio/ringbuf.h"

namespace lowmic {

enum class TtsBackend {
    Auto = 0,
    DECtalk = 1,
    EspeakNg = 2,
    Espeak = 3,
    Flite = 4,
    BuiltInSynth = 5,
};

struct TtsOptions {
    TtsBackend backend = TtsBackend::Auto;
    int        dectalk_voice = 0;     // 0=Paul,1=Betty,2=Harry,3=Frank,4=Dennis,5=Kit,6=Ursula,7=Rita,8=Wendy
    bool       dectalk_phonemes = true; // Enables [:phone on] for singing / inline commands
    int        speed_wpm = 180;       // 75 .. 450
    float      pitch_scale = 1.0f;    // 0.5 .. 2.0
    float      volume = 0.95f;        // 0.0 .. 2.0
    bool       send_to_mic = true;
    bool       monitor_local = true;
    std::string voice = "en";
};

class TtsEngine {
public:
    explicit TtsEngine(lowmic_ring_t *ring, uint32_t sample_rate = 48000);
    ~TtsEngine();

    bool has_dectalk() const { return !dectalk_dir_.empty(); }
    bool has_espeak_ng() const { return has_espeak_ng_; }
    bool has_espeak() const { return has_espeak_; }
    bool has_flite() const { return has_flite_; }
    std::string active_backend_name(TtsBackend req) const;

    void speak(const std::string &text, const TtsOptions &opts);
    void stop();
    bool is_speaking() const;
    std::string last_error() const;

private:
    lowmic_ring_t *ring_;
    uint32_t       sample_rate_;
    std::string    dectalk_dir_;
    bool           has_espeak_ng_ = false;
    bool           has_espeak_ = false;
    bool           has_flite_ = false;

    std::atomic<bool> cancel_{false};
    std::atomic<bool> speaking_{false};
    std::thread       worker_;
    std::string       last_err_;

    uint32_t sdl_audio_dev_ = 0;

    void init_local_monitor();
    void close_local_monitor();

    std::vector<float> synthesize(const std::string &text, const TtsOptions &opts, std::string &err_out);
    std::vector<float> synth_dectalk(const std::string &text, const TtsOptions &opts, std::string &err_out);
    std::vector<float> synth_external_wav(const std::vector<std::string> &argv, std::string &err_out);
    std::vector<float> synth_builtin_formant(const std::string &text, const TtsOptions &opts);

    static bool parse_wav_to_f32(const std::vector<uint8_t> &wav, uint32_t target_rate, std::vector<float> &out);
    static std::vector<float> resample_i16_mono(const uint8_t *raw, size_t bytes, uint32_t src_rate, uint32_t dst_rate);
    static std::string find_dectalk_dir();
    static bool command_exists(const char *cmd);
};

} // namespace lowmic

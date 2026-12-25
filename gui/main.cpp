#include <SDL.h>
#include <SDL_opengl.h>

#include "imgui.h"
#include "imgui_impl_opengl3.h"
#include "imgui_impl_sdl2.h"

#include "../internal/audio/pipewire.h"
#include "../internal/audio/ringbuf.h"
#include "mpv_player.h"
#include "net_receiver.h"
#include "tts.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace {

void apply_dark_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle &s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 10.0f;
    s.FrameRounding = 7.0f;
    s.GrabRounding = 6.0f;
    s.ScrollbarRounding = 6.0f;
    s.WindowPadding = ImVec2(14, 12);
    s.FramePadding = ImVec2(10, 6);
    s.ItemSpacing = ImVec2(9, 8);

    ImVec4 *c = s.Colors;
    c[ImGuiCol_WindowBg]         = ImVec4(0.051f, 0.067f, 0.090f, 1.00f); // #0D1117
    c[ImGuiCol_ChildBg]          = ImVec4(0.086f, 0.106f, 0.133f, 1.00f); // #161B22
    c[ImGuiCol_Border]           = ImVec4(0.188f, 0.212f, 0.239f, 1.00f); // #30363D
    c[ImGuiCol_FrameBg]          = ImVec4(0.051f, 0.067f, 0.090f, 1.00f);
    c[ImGuiCol_FrameBgHovered]   = ImVec4(0.129f, 0.149f, 0.176f, 1.00f);
    c[ImGuiCol_FrameBgActive]    = ImVec4(0.160f, 0.190f, 0.225f, 1.00f);
    c[ImGuiCol_Button]           = ImVec4(0.129f, 0.149f, 0.176f, 1.00f);
    c[ImGuiCol_ButtonHovered]    = ImVec4(0.188f, 0.212f, 0.239f, 1.00f);
    c[ImGuiCol_ButtonActive]     = ImVec4(0.133f, 0.773f, 0.369f, 0.85f);
    c[ImGuiCol_SliderGrab]       = ImVec4(0.133f, 0.773f, 0.369f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.220f, 0.860f, 0.460f, 1.00f);
    c[ImGuiCol_CheckMark]        = ImVec4(0.133f, 0.773f, 0.369f, 1.00f);
    c[ImGuiCol_Header]           = ImVec4(0.133f, 0.773f, 0.369f, 0.25f);
    c[ImGuiCol_HeaderHovered]    = ImVec4(0.133f, 0.773f, 0.369f, 0.40f);
    c[ImGuiCol_HeaderActive]     = ImVec4(0.133f, 0.773f, 0.369f, 0.55f);
    c[ImGuiCol_Tab]              = ImVec4(0.086f, 0.106f, 0.133f, 1.00f);
    c[ImGuiCol_TabHovered]       = ImVec4(0.133f, 0.773f, 0.369f, 0.35f);
    c[ImGuiCol_TabActive]        = ImVec4(0.133f, 0.773f, 0.369f, 0.25f);
    c[ImGuiCol_Text]             = ImVec4(0.941f, 0.965f, 0.988f, 1.00f);
    c[ImGuiCol_TextDisabled]     = ImVec4(0.545f, 0.580f, 0.620f, 1.00f);
    c[ImGuiCol_PlotLines]        = ImVec4(0.133f, 0.773f, 0.369f, 1.00f);
    c[ImGuiCol_PlotHistogram]    = ImVec4(0.133f, 0.773f, 0.369f, 1.00f);
}

void draw_vu_meter(float peak, float height = 13.0f) {
    peak = std::clamp(peak, 0.0f, 1.0f);
    ImVec2 pos = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImDrawList *dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + height), IM_COL32(33, 38, 45, 255), 6.0f);

    float fill_w = w * peak;
    if (fill_w > 2.0f) {
        ImU32 col = IM_COL32(34, 197, 94, 255);
        if (peak > 0.82f) col = IM_COL32(239, 68, 68, 255);
        else if (peak > 0.60f) col = IM_COL32(234, 179, 8, 255);
        dl->AddRectFilled(pos, ImVec2(pos.x + fill_w, pos.y + height), col, 6.0f);
    }
    ImGui::Dummy(ImVec2(w, height));
}

bool preset_button(const char *label, bool active, float width) {
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.133f, 0.773f, 0.369f, 0.25f));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.133f, 0.773f, 0.369f, 1.00f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    }
    bool clicked = ImGui::Button(label, ImVec2(width, 30));
    if (active) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(2);
    }
    return clicked;
}

std::string fmt_time(double sec) {
    if (sec < 0.0) sec = 0.0;
    int s = static_cast<int>(sec);
    int m = s / 60;
    int h = m / 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", h, m % 60, s % 60);
    else std::snprintf(buf, sizeof(buf), "%02d:%02d", m, s % 60);
    return buf;
}

} // namespace

int main(int argc, char **argv) {
    uint32_t sample_rate = 48000;
    uint32_t quantum = 256;
    uint32_t target_ms = 20;
    int udp_port = 8444;
    int tcp_port = 8445;
    int disc_port = 8446;

    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
            std::printf("LowMic Desktop GUI (Dear ImGui + PipeWire + DECtalk TTS + mpv YouTube)\n"
                        "Usage: %s [--quantum 128|256] [--latency 10|20|40] [--udp-port 8444] [--tcp-port 8445]\n",
                        argv[0]);
            return 0;
        } else if (std::strcmp(argv[i], "--quantum") == 0 && i + 1 < argc) {
            quantum = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--latency") == 0 && i + 1 < argc) {
            target_ms = static_cast<uint32_t>(std::atoi(argv[++i]));
        } else if (std::strcmp(argv[i], "--udp-port") == 0 && i + 1 < argc) {
            udp_port = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--tcp-port") == 0 && i + 1 < argc) {
            tcp_port = std::atoi(argv[++i]);
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const char *glsl_version = "#version 130";
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);

    SDL_Window *window = SDL_CreateWindow(
        "LowMic — Linux Virtual Mic + DECtalk TTS + YouTube (mpv)",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        880, 760,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!window) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_GLContext gl_ctx = SDL_GL_CreateContext(window);
    SDL_GL_MakeCurrent(window, gl_ctx);
    SDL_GL_SetSwapInterval(1);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    apply_dark_theme();

    ImGui_ImplSDL2_InitForOpenGL(window, gl_ctx);
    ImGui_ImplOpenGL3_Init(glsl_version);

    // Core Audio Ring Buffer + Native PipeWire Virtual Microphone
    lowmic_ring_t *ring = lowmic_ring_alloc(sample_rate, target_ms);
    char pw_err[256]{};
    lowmic_pw_t *pw = lowmic_pw_start(
        ring, "lowmic_virtual_mic", "LowMic Virtual Microphone",
        sample_rate, quantum, pw_err, sizeof(pw_err));

    {
        // Scoped so NetReceiver, TtsEngine, and MpvPlayer destroy cleanly BEFORE ring is freed
        lowmic::NetReceiver receiver(ring, udp_port, tcp_port, disc_port);
        std::string net_err;
        bool net_ok = receiver.start(net_err);
        std::string lan_ip = lowmic::NetReceiver::preferred_lan_ip();

        lowmic::TtsEngine tts(ring, sample_rate);
        lowmic::TtsOptions tts_opts{};

        lowmic::MpvPlayer mpv(ring, sample_rate);
        lowmic::MpvOptions mpv_opts{};

    // GUI State
    int preset_idx = (target_ms <= 12) ? 0 : ((target_ms <= 25) ? 1 : 2);
    float gain_pct = 100.0f;
    float gate_db = -90.0f;
    bool muted = false;

    char tts_input[512] = "";
    bool refocus_tts = false;
    int backend_idx = 0; // Auto -> DECtalk
    std::deque<std::string> tts_history;

    const std::vector<std::pair<const char *, const char *>> quick_phrases = {
        {"Hello!", "Hello everyone!"},
        {"BRB", "Be right back."},
        {"John Madden", "John Madden! John Madden! Football!"},
        {"AEIOU", "aeiou aeiou aeiou"},
        {"Sing Scale", "[duw<300,20> riy<300,22> miy<300,24> faa<300,25> sow<300,27> laa<300,29> tiy<300,31> duw<500,32>]"},
    };

    char yt_input[512] = "";
    std::deque<std::string> yt_history;

    std::array<float, 120> peak_hist{};
    int hist_idx = 0;

    auto trigger_speak = [&](const std::string &txt) {
        if (txt.empty()) return;
        tts_opts.backend = static_cast<lowmic::TtsBackend>(backend_idx);
        tts.speak(txt, tts_opts);
        if (tts_history.empty() || tts_history.front() != txt) {
            tts_history.push_front(txt);
            if (tts_history.size() > 6) tts_history.pop_back();
        }
    };

    auto trigger_play_yt = [&](const std::string &q) {
        if (q.empty()) return;
        mpv.play(q, mpv_opts);
        if (yt_history.empty() || yt_history.front() != q) {
            yt_history.push_front(q);
            if (yt_history.size() > 6) yt_history.pop_back();
        }
    };

    bool running = true;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            ImGui_ImplSDL2_ProcessEvent(&ev);
            if (ev.type == SDL_QUIT) running = false;
            if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE
                && ev.window.windowID == SDL_GetWindowID(window)) {
                running = false;
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        lowmic_stats_t st{};
        lowmic_ring_get_stats(ring, &st);
        lowmic::ReceiverStatus rs = receiver.status();
        lowmic::MpvStatus ms = mpv.status();

        peak_hist[hist_idx] = st.peak;
        hist_idx = (hist_idx + 1) % static_cast<int>(peak_hist.size());

        const ImGuiViewport *vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->Pos);
        ImGui::SetNextWindowSize(vp->Size);
        ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoDecoration
                                    | ImGuiWindowFlags_NoMove
                                    | ImGuiWindowFlags_NoResize
                                    | ImGuiWindowFlags_NoBringToFrontOnFocus;

        ImGui::Begin("LowMicRoot", nullptr, root_flags);

        // --- Header ---
        ImGui::SetWindowFontScale(1.28f);
        ImGui::Text("LowMic");
        ImGui::SetWindowFontScale(1.0f);
        ImGui::SameLine();
        ImGui::TextDisabled("Linux Virtual Mic  •  DECtalk TTS  •  YouTube (mpv)");

        ImGui::SameLine(ImGui::GetWindowWidth() - 250.0f);
        if (rs.connected) {
            ImGui::TextColored(ImVec4(0.133f, 0.773f, 0.369f, 1.0f), "● LIVE (%s)", rs.transport.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.545f, 0.580f, 0.620f, 1.0f), "○ Waiting for phone");
        }

        // --- Status & Connection Card ---
        ImGui::BeginChild("ConnCard", ImVec2(0, 82), ImGuiChildFlags_Border);
        if (pw != nullptr && lowmic_pw_is_healthy(pw)) {
            ImGui::TextColored(ImVec4(0.133f, 0.773f, 0.369f, 1.0f),
                               "PipeWire Virtual Mic: Active (%s)",
                               st.pw_active ? "IN USE BY APP" : "Standby");
        } else {
            ImGui::TextColored(ImVec4(0.937f, 0.267f, 0.267f, 1.0f),
                               "PipeWire Error: %s", pw_err[0] ? pw_err : "not connected");
            ImGui::SameLine();
            if (ImGui::SmallButton("Retry PipeWire")) {
                if (pw) { lowmic_pw_stop(pw); pw = nullptr; }
                pw_err[0] = '\0';
                pw = lowmic_pw_start(ring, "lowmic_virtual_mic", "LowMic Virtual Microphone",
                                     sample_rate, quantum, pw_err, sizeof(pw_err));
            }
        }
        if (net_ok) {
            ImGui::Text("Android Wi-Fi IP: %s  (UDP :%d, Auto-Discovery :%d)  |  USB TCP :%d",
                        lan_ip.c_str(), udp_port, disc_port, tcp_port);
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy IP")) SDL_SetClipboardText(lan_ip.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.961f, 0.620f, 0.043f, 1.0f), "Network: %s", net_err.c_str());
        }
        if (rs.connected) {
            ImGui::TextDisabled("Phone: %s  |  Rate: %u Hz  |  Packets: %llu",
                                rs.remote_addr.c_str(), rs.sample_rate,
                                static_cast<unsigned long long>(rs.packets));
        } else {
            ImGui::TextDisabled("Select 'LowMic Virtual Microphone' in Discord / OBS / Games. DECtalk TTS & YouTube work with or without phone.");
        }
        ImGui::EndChild();

        // --- Microphone Controls & Live Meter Card ---
        ImGui::BeginChild("MicCard", ImVec2(0, 178), ImGuiChildFlags_Border);
        ImGui::Text("Microphone Level & Latency");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 235.0f);
        ImGui::TextDisabled("Buf: %.1f ms | Drops: %llu/%llu",
                            st.buf_ms,
                            static_cast<unsigned long long>(st.overflows),
                            static_cast<unsigned long long>(st.underruns));

        draw_vu_meter(st.peak, 12.0f);
        ImGui::PlotLines("##wave", peak_hist.data(), static_cast<int>(peak_hist.size()),
                         hist_idx, nullptr, 0.0f, 1.0f, ImVec2(-1.0f, 34.0f));

        float avail_w = ImGui::GetContentRegionAvail().x;
        float btn_w = (avail_w - 145.0f - 28.0f) / 3.0f;
        if (preset_button("Turbo (10ms)", preset_idx == 0, btn_w)) { preset_idx = 0; lowmic_ring_set_target_ms(ring, 10); }
        ImGui::SameLine();
        if (preset_button("Balanced (20ms)", preset_idx == 1, btn_w)) { preset_idx = 1; lowmic_ring_set_target_ms(ring, 20); }
        ImGui::SameLine();
        if (preset_button("Stable (40ms)", preset_idx == 2, btn_w)) { preset_idx = 2; lowmic_ring_set_target_ms(ring, 40); }
        ImGui::SameLine();
        if (muted) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.961f, 0.620f, 0.043f, 0.35f));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.961f, 0.620f, 0.043f, 1.0f));
        }
        if (ImGui::Button(muted ? "UNMUTE MIC" : "MUTE MIC", ImVec2(145.0f, 30.0f))) {
            muted = !muted;
            lowmic_ring_set_dsp(ring, gain_pct / 100.0f, (gate_db <= -89.0f) ? -96.0f : gate_db, muted ? 1 : 0);
        }
        if (muted) ImGui::PopStyleColor(2);

        ImGui::SetNextItemWidth(avail_w * 0.48f - 80.0f);
        if (ImGui::SliderFloat("Mic Gain", &gain_pct, 0.0f, 300.0f, "%.0f%%")) {
            lowmic_ring_set_dsp(ring, gain_pct / 100.0f, (gate_db <= -89.0f) ? -96.0f : gate_db, muted ? 1 : 0);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(avail_w * 0.48f - 90.0f);
        const char *gate_fmt = (gate_db <= -89.0f) ? "Off" : "%.0f dB";
        if (ImGui::SliderFloat("Noise Gate", &gate_db, -90.0f, -20.0f, gate_fmt)) {
            lowmic_ring_set_dsp(ring, gain_pct / 100.0f, (gate_db <= -89.0f) ? -96.0f : gate_db, muted ? 1 : 0);
        }
        ImGui::EndChild();

        // --- Bottom Tabs: DECtalk TTS & YouTube (mpv) ---
        if (ImGui::BeginTabBar("MainTabs")) {
            // ======================== TAB 1: DECTALK TTS ========================
            if (ImGui::BeginTabItem("DECtalk TTS")) {
                ImGui::BeginChild("TtsCard", ImVec2(0, 0), ImGuiChildFlags_Border);
                ImGui::Text("DECtalk Text-to-Speech");
                if (tts.is_speaking()) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.133f, 0.773f, 0.369f, 1.0f), "  ● SPEAKING");
                }

                float tts_w = ImGui::GetContentRegionAvail().x;
                ImGui::SetNextItemWidth(tts_w - 190.0f);
                if (refocus_tts) {
                    ImGui::SetKeyboardFocusHere();
                    refocus_tts = false;
                }
                bool enter_pressed = ImGui::InputTextWithHint(
                    "##tts_text", "Type text or DECtalk singing commands (e.g. [hxeh<300,22>low<400,25>])...",
                    tts_input, sizeof(tts_input),
                    ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.137f, 0.525f, 0.212f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.180f, 0.627f, 0.263f, 1.0f));
                bool speak_clicked = ImGui::Button("Speak", ImVec2(90.0f, 0.0f));
                ImGui::PopStyleColor(2);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.650f, 0.160f, 0.160f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.855f, 0.212f, 0.200f, 1.0f));
                if (ImGui::Button("Stop", ImVec2(80.0f, 0.0f))) tts.stop();
                ImGui::PopStyleColor(2);

                if ((enter_pressed || speak_clicked) && tts_input[0] != '\0') {
                    trigger_speak(tts_input);
                    tts_input[0] = '\0';
                    if (enter_pressed) refocus_tts = true;
                }

                ImGui::TextDisabled("Quick phrases:");
                for (size_t i = 0; i < quick_phrases.size(); i++) {
                    if (i > 0) ImGui::SameLine();
                    if (ImGui::SmallButton(quick_phrases[i].first)) {
                        trigger_speak(quick_phrases[i].second);
                    }
                }

                ImGui::Separator();

                const char *voices[] = {
                    "Paul (Classic)", "Betty", "Harry (Deep)", "Frank (Old)",
                    "Dennis", "Kit (Kid)", "Ursula", "Rita", "Wendy (Whisper)"
                };
                const char *backends[] = {
                    "Auto (DECtalk)", "DECtalk", "espeak-ng", "espeak", "flite", "Built-in Synth"
                };

                ImGui::SetNextItemWidth(185.0f);
                ImGui::Combo("DECtalk Voice", &tts_opts.dectalk_voice, voices, IM_ARRAYSIZE(voices));
                ImGui::SameLine();
                ImGui::SetNextItemWidth(165.0f);
                ImGui::Combo("Engine", &backend_idx, backends, IM_ARRAYSIZE(backends));
                ImGui::SameLine();
                ImGui::Checkbox("Phonemes / Singing", &tts_opts.dectalk_phonemes);

                float cw = ImGui::GetContentRegionAvail().x;
                ImGui::SetNextItemWidth(cw * 0.29f);
                ImGui::SliderInt("Speed", &tts_opts.speed_wpm, 75, 450, "%d wpm");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(cw * 0.24f);
                ImGui::SliderFloat("Pitch", &tts_opts.pitch_scale, 0.5f, 2.0f, "%.2fx");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(cw * 0.24f);
                float vol_pct = tts_opts.volume * 100.0f;
                if (ImGui::SliderFloat("Vol", &vol_pct, 0.0f, 200.0f, "%.0f%%")) {
                    tts_opts.volume = vol_pct / 100.0f;
                    lowmic_ring_set_tts_gain(ring, tts_opts.volume);
                }

                ImGui::Checkbox("Send TTS to Virtual Mic (Discord/OBS)", &tts_opts.send_to_mic);
                ImGui::SameLine();
                ImGui::Checkbox("Hear on My Speakers", &tts_opts.monitor_local);
                ImGui::SameLine();
                ImGui::TextDisabled("Active: %s",
                                    tts.active_backend_name(static_cast<lowmic::TtsBackend>(backend_idx)).c_str());

                if (!tts.last_error().empty()) {
                    ImGui::TextColored(ImVec4(0.961f, 0.620f, 0.043f, 1.0f), "TTS Note: %s", tts.last_error().c_str());
                }

                if (!tts_history.empty()) {
                    ImGui::Spacing();
                    ImGui::TextDisabled("Recent (click to repeat):");
                    for (size_t i = 0; i < tts_history.size(); i++) {
                        ImGui::PushID(static_cast<int>(i));
                        if (ImGui::Selectable(tts_history[i].c_str())) trigger_speak(tts_history[i]);
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            // ======================== TAB 2: YOUTUBE / MPV ========================
            if (ImGui::BeginTabItem("YouTube / Media (mpv)")) {
                ImGui::BeginChild("MpvCard", ImVec2(0, 0), ImGuiChildFlags_Border);
                ImGui::Text("YouTube Video & Audio Player (mpv -> Virtual Mic)");
                if (ms.running) {
                    ImGui::SameLine();
                    if (ms.paused) {
                        ImGui::TextColored(ImVec4(0.961f, 0.620f, 0.043f, 1.0f), "  ⏸ PAUSED");
                    } else {
                        ImGui::TextColored(ImVec4(0.133f, 0.773f, 0.369f, 1.0f), "  ▶ PLAYING");
                    }
                }

                float yt_w = ImGui::GetContentRegionAvail().x;
                ImGui::SetNextItemWidth(yt_w - 190.0f);
                bool yt_enter = ImGui::InputTextWithHint(
                    "##yt_url", "Paste YouTube URL or type a YouTube search query + press Enter...",
                    yt_input, sizeof(yt_input),
                    ImGuiInputTextFlags_EnterReturnsTrue);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.137f, 0.525f, 0.212f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.180f, 0.627f, 0.263f, 1.0f));
                bool play_clicked = ImGui::Button("Play", ImVec2(90.0f, 0.0f));
                ImGui::PopStyleColor(2);
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.650f, 0.160f, 0.160f, 1.0f));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.855f, 0.212f, 0.200f, 1.0f));
                if (ImGui::Button("Stop##mpv", ImVec2(80.0f, 0.0f))) mpv.stop();
                ImGui::PopStyleColor(2);

                if ((yt_enter || play_clicked) && yt_input[0] != '\0') {
                    trigger_play_yt(yt_input);
                }

                // Playback Transport & Progress
                if (ms.running) {
                    ImGui::TextWrapped("Now Playing: %s", ms.title.c_str());
                    float frac = (ms.duration > 0.5) ? static_cast<float>(std::clamp(ms.time_pos / ms.duration, 0.0, 1.0)) : 0.0f;
                    std::string overlay = fmt_time(ms.time_pos) + " / " + (ms.duration > 0.5 ? fmt_time(ms.duration) : "--:--");
                    ImGui::ProgressBar(frac, ImVec2(-1.0f, 18.0f), overlay.c_str());

                    if (ImGui::Button(ms.paused ? "Resume" : "Pause", ImVec2(90.0f, 0.0f))) mpv.toggle_pause();
                    ImGui::SameLine();
                    if (ImGui::Button("-10s", ImVec2(64.0f, 0.0f))) mpv.seek_relative(-10.0);
                    ImGui::SameLine();
                    if (ImGui::Button("+10s", ImVec2(64.0f, 0.0f))) mpv.seek_relative(10.0);
                } else {
                    ImGui::TextDisabled("Status: Idle  |  mpv: %s  |  yt-dlp: %s",
                                        mpv.has_mpv() ? "OK" : "missing",
                                        mpv.has_ytdlp() ? "OK" : "missing");
                }

                ImGui::Separator();

                bool opt_changed = false;
                ImGui::Checkbox("Show Video Window", &mpv_opts.show_video);
                ImGui::SameLine();
                opt_changed |= ImGui::Checkbox("Send Audio to Virtual Mic", &mpv_opts.send_to_mic);
                ImGui::SameLine();
                opt_changed |= ImGui::Checkbox("Hear on My Speakers##mpv", &mpv_opts.monitor_local);

                float mvol = mpv_opts.volume * 100.0f;
                ImGui::SetNextItemWidth(260.0f);
                if (ImGui::SliderFloat("YouTube Volume", &mvol, 0.0f, 200.0f, "%.0f%%")) {
                    mpv_opts.volume = mvol / 100.0f;
                    opt_changed = true;
                }
                if (opt_changed) {
                    mpv.set_live_options(mpv_opts.send_to_mic, mpv_opts.monitor_local, mpv_opts.volume);
                }

                if (!ms.error.empty()) {
                    ImGui::TextColored(ImVec4(0.937f, 0.267f, 0.267f, 1.0f), "mpv Error: %s", ms.error.c_str());
                }

                if (!yt_history.empty()) {
                    ImGui::Spacing();
                    ImGui::TextDisabled("Recent YouTube URLs / Queries (click to replay):");
                    for (size_t i = 0; i < yt_history.size(); i++) {
                        ImGui::PushID(1000 + static_cast<int>(i));
                        if (ImGui::Selectable(yt_history[i].c_str())) {
                            std::strncpy(yt_input, yt_history[i].c_str(), sizeof(yt_input) - 1);
                            trigger_play_yt(yt_history[i]);
                        }
                        ImGui::PopID();
                    }
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::End();

        ImGui::Render();
        glViewport(0, 0, static_cast<int>(io.DisplaySize.x), static_cast<int>(io.DisplaySize.y));
        glClearColor(0.051f, 0.067f, 0.090f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        SDL_GL_SwapWindow(window);
    }

    mpv.stop();
    tts.stop();
    receiver.stop();
    } // end scoped engines

    if (pw) lowmic_pw_stop(pw);
    lowmic_ring_free(ring);

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl_ctx);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

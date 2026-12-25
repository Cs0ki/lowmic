package com.lowmic.app;

import android.annotation.SuppressLint;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.media.audiofx.AcousticEchoCanceler;
import android.media.audiofx.AutomaticGainControl;
import android.media.audiofx.NoiseSuppressor;
import android.os.Build;
import android.os.Process;

import java.io.DataInputStream;
import java.io.IOException;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

public final class AudioStreamer {

    public static final int SAMPLE_RATE = 48000;
    public static final int FRAME_SAMPLES = 256; // 5.33 ms per packet @ 48kHz
    public static final int FRAME_BYTES = FRAME_SAMPLES * 2; // Int16 mono

    public enum Transport {
        WIFI_UDP,
        USB_TCP
    }

    public static final class Config {
        public Transport transport = Transport.WIFI_UDP;
        public String host = "192.168.1.100";
        public int udpPort = Protocol.DEFAULT_UDP_PORT;
        public int tcpPort = Protocol.DEFAULT_TCP_PORT;
        public String preset = "balanced"; // turbo | balanced | stable
        public float gain = 1.0f;
        public float gateDb = -96.0f;
        public boolean muted = false;
        public boolean noiseSuppressor = true;
        public boolean rawMic = false;
    }

    public interface TelemetryListener {
        void onLevel(float peak);
        void onTelemetry(int rttMs, float pcBufMs, int drops, boolean pwActive);
        void onStatus(String status, boolean live, boolean error);
    }

    private final AtomicBoolean running = new AtomicBoolean(false);
    private final AtomicInteger seq = new AtomicInteger(0);
    private final Object netWriteLock = new Object();

    private volatile Config config;
    private volatile TelemetryListener listener;

    private Thread captureThread;
    private Thread pingThread;
    private Thread recvThread;

    private AudioRecord audioRecord;
    private NoiseSuppressor nsEffect;
    private AcousticEchoCanceler aecEffect;
    private AutomaticGainControl agcEffect;

    private DatagramSocket udpSocket;
    private InetAddress udpTargetAddr;
    private int udpTargetPort;

    private Socket tcpSocket;
    private OutputStream tcpOut;
    private DataInputStream tcpIn;

    public AudioStreamer(TelemetryListener listener) {
        this.listener = listener;
    }

    public boolean isRunning() {
        return running.get();
    }

    public void updateLiveConfig(String preset, float gain, float gateDb, boolean muted) {
        Config c = this.config;
        if (c == null) return;
        c.preset = preset;
        c.gain = gain;
        c.gateDb = gateDb;
        c.muted = muted;
        if (running.get()) {
            new Thread(this::sendConfigPacket, "lowmic-cfg").start();
        }
    }

    public void start(Config cfg) {
        if (!running.compareAndSet(false, true)) return;
        this.config = cfg;
        seq.set(0);

        captureThread = new Thread(this::runCaptureLoop, "lowmic-audio-rt");
        captureThread.start();
    }

    public void stop() {
        if (!running.compareAndSet(true, false)) return;
        // Send graceful BYE packet before tearing down sockets
        try {
            sendPacket(Protocol.buildBye(seq.incrementAndGet()));
        } catch (Exception ignored) {
        }
        closeSockets();
        releaseAudio();
        if (captureThread != null) captureThread.interrupt();
        if (pingThread != null) pingThread.interrupt();
        if (recvThread != null) recvThread.interrupt();
        notifyStatus("Disconnected", false, false);
    }

    @SuppressLint("MissingPermission")
    private void runCaptureLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_URGENT_AUDIO);
        Config cfg = this.config;

        try {
            notifyStatus("Connecting...", false, false);
            openTransport(cfg);

            int minBuf = AudioRecord.getMinBufferSize(
                    SAMPLE_RATE,
                    AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT
            );
            // Keep hardware capture buffer tight (at least minBuf, no huge multi-second buffer)
            int bufSize = Math.max(minBuf, FRAME_BYTES * 4);

            int source = cfg.rawMic
                    ? (Build.VERSION.SDK_INT >= 24 ? MediaRecorder.AudioSource.UNPROCESSED : MediaRecorder.AudioSource.MIC)
                    : MediaRecorder.AudioSource.VOICE_COMMUNICATION;

            AudioRecord.Builder builder = new AudioRecord.Builder()
                    .setAudioSource(source)
                    .setAudioFormat(new AudioFormat.Builder()
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setSampleRate(SAMPLE_RATE)
                            .setChannelMask(AudioFormat.CHANNEL_IN_MONO)
                            .build())
                    .setBufferSizeInBytes(bufSize);

            audioRecord = builder.build();
            if (audioRecord.getState() != AudioRecord.STATE_INITIALIZED) {
                // Fallback to standard MIC source if UNPROCESSED/VOICE_COMMUNICATION failed
                audioRecord.release();
                audioRecord = new AudioRecord(
                        MediaRecorder.AudioSource.MIC,
                        SAMPLE_RATE,
                        AudioFormat.CHANNEL_IN_MONO,
                        AudioFormat.ENCODING_PCM_16BIT,
                        bufSize
                );
            }
            if (audioRecord.getState() != AudioRecord.STATE_INITIALIZED) {
                throw new IOException("Failed to initialize Android AudioRecord");
            }

            attachAudioEffects(audioRecord.getAudioSessionId(), cfg);
            sendConfigPacket();
            startTelemetryLoops();

            audioRecord.startRecording();
            String modeLabel = (cfg.transport == Transport.USB_TCP)
                    ? "LIVE (USB Wired)"
                    : "LIVE (Wi-Fi UDP)";
            notifyStatus(modeLabel, true, false);

            // Preallocate reusable packet buffer: [2-byte TCP len?][12-byte header][FRAME_BYTES PCM]
            byte[] udpPkt = new byte[Protocol.HEADER_SIZE + FRAME_BYTES];
            byte[] tcpFrame = new byte[2 + Protocol.HEADER_SIZE + FRAME_BYTES];
            byte[] pcmBuf = new byte[FRAME_BYTES];

            long lastMeterNs = 0;

            while (running.get()) {
                int read = audioRecord.read(pcmBuf, 0, FRAME_BYTES, AudioRecord.READ_BLOCKING);
                if (read <= 0) {
                    if (read < 0) break;
                    continue;
                }

                // Compute peak level for UI meter (~30fps updates)
                long nowNs = System.nanoTime();
                if (nowNs - lastMeterNs > 33_000_000L) {
                    lastMeterNs = nowNs;
                    float peak = computePeak(pcmBuf, read);
                    if (cfg.muted) peak = 0f;
                    TelemetryListener l = this.listener;
                    if (l != null) l.onLevel(peak);
                }

                int s = seq.incrementAndGet();
                byte flags = cfg.muted ? Protocol.FLAG_MUTED : (byte) 0;

                if (cfg.transport == Transport.WIFI_UDP) {
                    Protocol.writeHeader(udpPkt, 0, Protocol.TYPE_AUDIO_PCM16, flags, SAMPLE_RATE, s);
                    System.arraycopy(pcmBuf, 0, udpPkt, Protocol.HEADER_SIZE, read);
                    sendUdpRaw(udpPkt, Protocol.HEADER_SIZE + read);
                } else {
                    int totalLen = Protocol.HEADER_SIZE + read;
                    Protocol.putShortLE(tcpFrame, 0, totalLen);
                    Protocol.writeHeader(tcpFrame, 2, Protocol.TYPE_AUDIO_PCM16, flags, SAMPLE_RATE, s);
                    System.arraycopy(pcmBuf, 0, tcpFrame, 2 + Protocol.HEADER_SIZE, read);
                    sendTcpRaw(tcpFrame, 2 + totalLen);
                }
            }
        } catch (Exception e) {
            if (running.get()) {
                notifyStatus("Error: " + e.getMessage(), false, true);
            }
        } finally {
            running.set(false);
            closeSockets();
            releaseAudio();
        }
    }

    private void openTransport(Config cfg) throws IOException {
        if (cfg.transport == Transport.WIFI_UDP) {
            udpTargetAddr = InetAddress.getByName(cfg.host.trim());
            udpTargetPort = cfg.udpPort;
            udpSocket = new DatagramSocket();
            try {
                // DSCP EF (46 << 2 = 0xB8) marks packets as real-time voice for Wi-Fi WMM QoS!
                udpSocket.setTrafficClass(0xB8);
                udpSocket.setSendBufferSize(16384);
            } catch (Exception ignored) {
            }
        } else {
            // USB mode uses `adb reverse tcp:8445 tcp:8445` -> connect to localhost:8445
            String targetHost = "127.0.0.1";
            tcpSocket = new Socket();
            tcpSocket.setTcpNoDelay(true);
            try {
                tcpSocket.setTrafficClass(0xB8);
                tcpSocket.setSendBufferSize(8192);
            } catch (Exception ignored) {
            }
            tcpSocket.connect(new InetSocketAddress(targetHost, cfg.tcpPort), 2500);
            tcpOut = tcpSocket.getOutputStream();
            tcpIn = new DataInputStream(tcpSocket.getInputStream());
        }
    }

    private void attachAudioEffects(int sessionId, Config cfg) {
        if (cfg.rawMic) return;
        try {
            if (NoiseSuppressor.isAvailable()) {
                nsEffect = NoiseSuppressor.create(sessionId);
                if (nsEffect != null) nsEffect.setEnabled(cfg.noiseSuppressor);
            }
            if (AcousticEchoCanceler.isAvailable()) {
                aecEffect = AcousticEchoCanceler.create(sessionId);
                if (aecEffect != null) aecEffect.setEnabled(false);
            }
            if (AutomaticGainControl.isAvailable()) {
                agcEffect = AutomaticGainControl.create(sessionId);
                if (agcEffect != null) agcEffect.setEnabled(false);
            }
        } catch (Exception ignored) {
        }
    }

    private void startTelemetryLoops() {
        pingThread = new Thread(() -> {
            while (running.get()) {
                try {
                    sendPacket(Protocol.buildPing(System.currentTimeMillis(), seq.incrementAndGet()));
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    return;
                } catch (Exception ignored) {
                    return;
                }
            }
        }, "lowmic-ping");
        pingThread.start();

        recvThread = new Thread(() -> {
            byte[] buf = new byte[256];
            while (running.get()) {
                try {
                    int len;
                    if (config.transport == Transport.WIFI_UDP) {
                        DatagramSocket s = udpSocket;
                        if (s == null || s.isClosed()) return;
                        DatagramPacket dp = new DatagramPacket(buf, buf.length);
                        s.receive(dp);
                        len = dp.getLength();
                    } else {
                        DataInputStream in = tcpIn;
                        if (in == null) return;
                        byte[] lb = new byte[2];
                        in.readFully(lb);
                        len = Protocol.getShortLE(lb, 0);
                        if (len <= 0 || len > buf.length) return;
                        in.readFully(buf, 0, len);
                    }
                    Protocol.Pong pong = Protocol.parsePong(buf, len);
                    if (pong != null) {
                        int rtt = (int) Math.max(1, System.currentTimeMillis() - pong.clientTs);
                        TelemetryListener l = this.listener;
                        if (l != null) {
                            l.onTelemetry(rtt, pong.bufMs, pong.drops, pong.pwActive);
                        }
                    }
                } catch (Exception e) {
                    return;
                }
            }
        }, "lowmic-pong");
        recvThread.start();
    }

    private void sendConfigPacket() {
        Config c = this.config;
        if (c == null) return;
        byte[] pkt = Protocol.buildConfig(c.preset, c.gain, c.gateDb, c.muted, SAMPLE_RATE, seq.incrementAndGet());
        try {
            sendPacket(pkt);
        } catch (Exception ignored) {
        }
    }

    private void sendPacket(byte[] pkt) throws IOException {
        Config c = this.config;
        if (c == null) return;
        if (c.transport == Transport.WIFI_UDP) {
            sendUdpRaw(pkt, pkt.length);
        } else {
            byte[] framed = new byte[2 + pkt.length];
            Protocol.putShortLE(framed, 0, pkt.length);
            System.arraycopy(pkt, 0, framed, 2, pkt.length);
            sendTcpRaw(framed, framed.length);
        }
    }

    private void sendUdpRaw(byte[] data, int len) throws IOException {
        DatagramSocket s = udpSocket;
        if (s == null || s.isClosed()) return;
        synchronized (netWriteLock) {
            s.send(new DatagramPacket(data, len, udpTargetAddr, udpTargetPort));
        }
    }

    private void sendTcpRaw(byte[] data, int len) throws IOException {
        OutputStream out = tcpOut;
        if (out == null) return;
        synchronized (netWriteLock) {
            out.write(data, 0, len);
            out.flush();
        }
    }

    private void closeSockets() {
        if (udpSocket != null) {
            try { udpSocket.close(); } catch (Exception ignored) {}
            udpSocket = null;
        }
        if (tcpSocket != null) {
            try { tcpSocket.close(); } catch (Exception ignored) {}
            tcpSocket = null;
            tcpOut = null;
            tcpIn = null;
        }
    }

    private void releaseAudio() {
        if (nsEffect != null) { try { nsEffect.release(); } catch (Exception ignored) {} nsEffect = null; }
        if (aecEffect != null) { try { aecEffect.release(); } catch (Exception ignored) {} aecEffect = null; }
        if (agcEffect != null) { try { agcEffect.release(); } catch (Exception ignored) {} agcEffect = null; }
        if (audioRecord != null) {
            try { audioRecord.stop(); } catch (Exception ignored) {}
            try { audioRecord.release(); } catch (Exception ignored) {}
            audioRecord = null;
        }
    }

    private void notifyStatus(String msg, boolean live, boolean error) {
        TelemetryListener l = this.listener;
        if (l != null) l.onStatus(msg, live, error);
    }

    private static float computePeak(byte[] pcmLE, int len) {
        int maxAbs = 0;
        for (int i = 0; i + 1 < len; i += 2) {
            int sample = (pcmLE[i] & 0xFF) | (pcmLE[i + 1] << 8);
            int a = Math.abs(sample);
            if (a > maxAbs) maxAbs = a;
        }
        return Math.min(1.0f, maxAbs / 32768.0f);
    }
}

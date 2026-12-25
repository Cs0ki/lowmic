package com.lowmic.app;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

public final class Protocol {
    public static final byte MAGIC0 = 'L';
    public static final byte MAGIC1 = 'M';
    public static final int HEADER_SIZE = 12;

    public static final byte TYPE_AUDIO_PCM16 = 0x01;
    public static final byte TYPE_PING = 0x02;
    public static final byte TYPE_PONG = 0x03;
    public static final byte TYPE_CONFIG = 0x04;
    public static final byte TYPE_BYE = 0x05;

    public static final byte FLAG_MUTED = 0x01;

    public static final int DEFAULT_UDP_PORT = 8444;
    public static final int DEFAULT_TCP_PORT = 8445;
    public static final int DEFAULT_DISCOVER_PORT = 8446;
    public static final String DISCOVER_MAGIC = "LOWMIC_DISCOVER_V1";

    private Protocol() {}

    public static void writeHeader(byte[] dst, int offset, byte type, byte flags, int sampleRate, int seq) {
        dst[offset] = MAGIC0;
        dst[offset + 1] = MAGIC1;
        dst[offset + 2] = type;
        dst[offset + 3] = flags;
        putIntLE(dst, offset + 4, sampleRate);
        putIntLE(dst, offset + 8, seq);
    }

    public static byte[] buildPing(long timestampMs, int seq) {
        byte[] pkt = new byte[HEADER_SIZE + 8];
        writeHeader(pkt, 0, TYPE_PING, (byte) 0, 0, seq);
        putLongLE(pkt, HEADER_SIZE, timestampMs);
        return pkt;
    }

    public static byte[] buildBye(int seq) {
        byte[] pkt = new byte[HEADER_SIZE];
        writeHeader(pkt, 0, TYPE_BYE, (byte) 0, 0, seq);
        return pkt;
    }

    public static byte[] buildConfig(String preset, float gain, float gateDb, boolean muted, int sampleRate, int seq) {
        String json = String.format(
                java.util.Locale.US,
                "{\"preset\":\"%s\",\"gain\":%.3f,\"gateDb\":%.1f,\"muted\":%s,\"sampleRate\":%d}",
                preset, gain, gateDb, muted ? "true" : "false", sampleRate
        );
        byte[] body = json.getBytes(StandardCharsets.UTF_8);
        byte[] pkt = new byte[HEADER_SIZE + body.length];
        writeHeader(pkt, 0, TYPE_CONFIG, muted ? FLAG_MUTED : (byte) 0, sampleRate, seq);
        System.arraycopy(body, 0, pkt, HEADER_SIZE, body.length);
        return pkt;
    }

    public static final class Pong {
        public final long clientTs;
        public final float bufMs;
        public final int drops;
        public final boolean pwActive;

        public Pong(long clientTs, float bufMs, int drops, boolean pwActive) {
            this.clientTs = clientTs;
            this.bufMs = bufMs;
            this.drops = drops;
            this.pwActive = pwActive;
        }
    }

    public static Pong parsePong(byte[] data, int len) {
        if (len < HEADER_SIZE + 17) return null;
        if (data[0] != MAGIC0 || data[1] != MAGIC1 || data[2] != TYPE_PONG) return null;
        ByteBuffer bb = ByteBuffer.wrap(data, HEADER_SIZE, 17).order(ByteOrder.LITTLE_ENDIAN);
        long ts = bb.getLong();
        float bufMs = bb.getFloat();
        int drops = bb.getInt();
        boolean active = bb.get() != 0;
        return new Pong(ts, bufMs, drops, active);
    }

    public static void putShortLE(byte[] dst, int off, int v) {
        dst[off] = (byte) (v & 0xFF);
        dst[off + 1] = (byte) ((v >>> 8) & 0xFF);
    }

    public static int getShortLE(byte[] src, int off) {
        return (src[off] & 0xFF) | ((src[off + 1] & 0xFF) << 8);
    }

    public static void putIntLE(byte[] dst, int off, int v) {
        dst[off] = (byte) (v & 0xFF);
        dst[off + 1] = (byte) ((v >>> 8) & 0xFF);
        dst[off + 2] = (byte) ((v >>> 16) & 0xFF);
        dst[off + 3] = (byte) ((v >>> 24) & 0xFF);
    }

    public static void putLongLE(byte[] dst, int off, long v) {
        for (int i = 0; i < 8; i++) {
            dst[off + i] = (byte) ((v >>> (i * 8)) & 0xFF);
        }
    }
}

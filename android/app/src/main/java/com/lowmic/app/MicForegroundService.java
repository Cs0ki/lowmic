package com.lowmic.app;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.graphics.drawable.Icon;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;

public final class MicForegroundService extends Service {

    public static final String ACTION_START = "com.lowmic.app.START";
    public static final String ACTION_STOP = "com.lowmic.app.STOP";
    public static final String ACTION_TOGGLE_MUTE = "com.lowmic.app.TOGGLE_MUTE";
    public static final String ACTION_UPDATE_CONFIG = "com.lowmic.app.UPDATE_CONFIG";

    public static final String EXTRA_TRANSPORT = "transport"; // "udp" or "usb"
    public static final String EXTRA_HOST = "host";
    public static final String EXTRA_UDP_PORT = "udpPort";
    public static final String EXTRA_TCP_PORT = "tcpPort";
    public static final String EXTRA_PRESET = "preset";
    public static final String EXTRA_GAIN = "gain";
    public static final String EXTRA_GATE_DB = "gateDb";
    public static final String EXTRA_MUTED = "muted";
    public static final String EXTRA_NS = "ns";
    public static final String EXTRA_RAW_MIC = "rawMic";

    private static final String CHANNEL_ID = "lowmic_bg_v2";
    private static final int NOTIF_ID = 1001;

    public interface Observer {
        void onStateChanged(boolean running, boolean muted, String status, boolean isError);
        void onLevel(float peak);
        void onTelemetry(int rttMs, float pcBufMs, int drops, boolean pwActive);
    }

    private static volatile Observer observer;
    private static volatile boolean isRunning = false;
    private static volatile boolean isMuted = false;
    private static volatile String lastStatus = "Disconnected";
    private static volatile boolean lastError = false;
    private static volatile int lastRttMs = -1;

    private AudioStreamer streamer;
    private PowerManager.WakeLock wakeLock;
    private WifiManager.WifiLock wifiLock;
    private AudioManager audioManager;
    private AudioFocusRequest focusRequest;
    private long lastNotifUpdateMs = 0;

    private String curPreset = "balanced";
    private float curGain = 1.0f;
    private float curGateDb = -96.0f;

    public static void setObserver(Observer obs) {
        observer = obs;
        if (obs != null) {
            obs.onStateChanged(isRunning, isMuted, lastStatus, lastError);
        }
    }

    public static boolean isActive() {
        return isRunning;
    }

    public static boolean isMutedState() {
        return isMuted;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        audioManager = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        createNotificationChannel();
        streamer = new AudioStreamer(new AudioStreamer.TelemetryListener() {
            @Override
            public void onLevel(float peak) {
                Observer o = observer;
                if (o != null) o.onLevel(peak);
            }

            @Override
            public void onTelemetry(int rttMs, float pcBufMs, int drops, boolean pwActive) {
                lastRttMs = rttMs;
                Observer o = observer;
                if (o != null) o.onTelemetry(rttMs, pcBufMs, drops, pwActive);
                long now = System.currentTimeMillis();
                if (now - lastNotifUpdateMs > 5000) {
                    lastNotifUpdateMs = now;
                    updateNotification();
                }
            }

            @Override
            public void onStatus(String status, boolean live, boolean error) {
                lastStatus = status;
                lastError = error;
                isRunning = live || (streamer != null && streamer.isRunning());
                Observer o = observer;
                if (o != null) o.onStateChanged(isRunning, isMuted, status, error);
                if (error) {
                    stopSelfSafely();
                } else if (live) {
                    updateNotification();
                }
            }
        });
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || intent.getAction() == null) {
            return START_NOT_STICKY;
        }
        String action = intent.getAction();
        switch (action) {
            case ACTION_START:
                handleStart(intent);
                return START_REDELIVER_INTENT;
            case ACTION_STOP:
                stopSelfSafely();
                return START_NOT_STICKY;
            case ACTION_TOGGLE_MUTE:
                isMuted = !isMuted;
                if (streamer != null) {
                    streamer.updateLiveConfig(curPreset, curGain, curGateDb, isMuted);
                }
                updateNotification();
                notifyObserver();
                return START_REDELIVER_INTENT;
            case ACTION_UPDATE_CONFIG:
                curPreset = intent.getStringExtra(EXTRA_PRESET);
                if (curPreset == null) curPreset = "balanced";
                curGain = intent.getFloatExtra(EXTRA_GAIN, 1.0f);
                curGateDb = intent.getFloatExtra(EXTRA_GATE_DB, -96.0f);
                isMuted = intent.getBooleanExtra(EXTRA_MUTED, isMuted);
                if (streamer != null) {
                    streamer.updateLiveConfig(curPreset, curGain, curGateDb, isMuted);
                }
                updateNotification();
                notifyObserver();
                return START_REDELIVER_INTENT;
        }
        return START_NOT_STICKY;
    }

    private void handleStart(Intent intent) {
        AudioStreamer.Config cfg = new AudioStreamer.Config();
        String tr = intent.getStringExtra(EXTRA_TRANSPORT);
        cfg.transport = "usb".equals(tr) ? AudioStreamer.Transport.USB_TCP : AudioStreamer.Transport.WIFI_UDP;
        cfg.host = intent.getStringExtra(EXTRA_HOST);
        if (cfg.host == null || cfg.host.trim().isEmpty()) cfg.host = "192.168.1.100";
        cfg.udpPort = intent.getIntExtra(EXTRA_UDP_PORT, Protocol.DEFAULT_UDP_PORT);
        cfg.tcpPort = intent.getIntExtra(EXTRA_TCP_PORT, Protocol.DEFAULT_TCP_PORT);
        cfg.preset = intent.getStringExtra(EXTRA_PRESET);
        if (cfg.preset == null) cfg.preset = "balanced";
        cfg.gain = intent.getFloatExtra(EXTRA_GAIN, 1.0f);
        cfg.gateDb = intent.getFloatExtra(EXTRA_GATE_DB, -96.0f);
        cfg.muted = intent.getBooleanExtra(EXTRA_MUTED, false);
        cfg.noiseSuppressor = intent.getBooleanExtra(EXTRA_NS, true);
        cfg.rawMic = intent.getBooleanExtra(EXTRA_RAW_MIC, false);

        curPreset = cfg.preset;
        curGain = cfg.gain;
        curGateDb = cfg.gateDb;
        isMuted = cfg.muted;
        isRunning = true;
        lastError = false;
        lastRttMs = -1;

        Notification notif = buildNotification();
        if (Build.VERSION.SDK_INT >= 30) {
            startForeground(NOTIF_ID, notif, ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE);
        } else {
            startForeground(NOTIF_ID, notif);
        }

        acquireLocks(cfg.transport == AudioStreamer.Transport.WIFI_UDP);
        requestAudioFocus();
        streamer.start(cfg);
        notifyObserver();
    }

    private void stopSelfSafely() {
        isRunning = false;
        isMuted = false;
        lastRttMs = -1;
        if (streamer != null) {
            streamer.stop();
        }
        abandonAudioFocus();
        releaseLocks();
        stopForeground(STOP_FOREGROUND_REMOVE);
        notifyObserver();
        stopSelf();
    }

    private void requestAudioFocus() {
        if (audioManager == null) return;
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                AudioAttributes attrs = new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_VOICE_COMMUNICATION)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                        .build();
                focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                        .setAudioAttributes(attrs)
                        .setWillPauseWhenDucked(false)
                        .setOnAudioFocusChangeListener(change -> {})
                        .build();
                audioManager.requestAudioFocus(focusRequest);
            }
        } catch (Exception ignored) {
        }
    }

    private void abandonAudioFocus() {
        if (audioManager == null || focusRequest == null) return;
        try {
            if (Build.VERSION.SDK_INT >= 26) {
                audioManager.abandonAudioFocusRequest(focusRequest);
            }
        } catch (Exception ignored) {
        }
        focusRequest = null;
    }

    private void acquireLocks(boolean needWifiLock) {
        PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
        if (pm != null && wakeLock == null) {
            wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "LowMic::ScreenOffMicLock");
            wakeLock.setReferenceCounted(false);
            wakeLock.acquire();
        }
        if (needWifiLock) {
            WifiManager wm = (WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wm != null && wifiLock == null) {
                int mode = Build.VERSION.SDK_INT >= 29
                        ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                        : WifiManager.WIFI_MODE_FULL_HIGH_PERF;
                wifiLock = wm.createWifiLock(mode, "LowMic::LowLatencyWifi");
                wifiLock.setReferenceCounted(false);
                wifiLock.acquire();
            }
        }
    }

    private void releaseLocks() {
        if (wakeLock != null && wakeLock.isHeld()) {
            try { wakeLock.release(); } catch (Exception ignored) {}
        }
        wakeLock = null;
        if (wifiLock != null && wifiLock.isHeld()) {
            try { wifiLock.release(); } catch (Exception ignored) {}
        }
        wifiLock = null;
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= 26) {
            // IMPORTANCE_DEFAULT with sound disabled makes the persistent status bar & lock-screen
            // indicator immediately visible without making noise or vibrating.
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID,
                    "LowMic Background Microphone",
                    NotificationManager.IMPORTANCE_DEFAULT
            );
            ch.setDescription("Shows when LowMic is streaming in the background (screen-off ready)");
            ch.setSound(null, null);
            ch.enableVibration(false);
            ch.setLockscreenVisibility(Notification.VISIBILITY_PUBLIC);
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) nm.createNotificationChannel(ch);
        }
    }

    private void updateNotification() {
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (nm != null && isRunning) {
            nm.notify(NOTIF_ID, buildNotification());
        }
    }

    private Notification buildNotification() {
        Intent openIntent = new Intent(this, MainActivity.class);
        PendingIntent openPI = PendingIntent.getActivity(
                this, 0, openIntent, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);

        Intent muteIntent = new Intent(this, MicForegroundService.class).setAction(ACTION_TOGGLE_MUTE);
        PendingIntent mutePI = PendingIntent.getService(
                this, 1, muteIntent, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);

        Intent stopIntent = new Intent(this, MicForegroundService.class).setAction(ACTION_STOP);
        PendingIntent stopPI = PendingIntent.getService(
                this, 2, stopIntent, PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);

        String title = isMuted
                ? "LowMic Running in Background (Muted)"
                : "LowMic Running in Background";
        String rttSuffix = (lastRttMs > 0) ? (" • " + lastRttMs + "ms RTT") : "";
        String text = isMuted
                ? "Mic muted • Screen-off OK"
                : (lastStatus + rttSuffix + " • Screen-off OK");

        Notification.Builder b = (Build.VERSION.SDK_INT >= 26)
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);

        b.setContentTitle(title)
                .setContentText(text)
                .setSmallIcon(R.drawable.ic_mic)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setCategory(Notification.CATEGORY_SERVICE)
                .setVisibility(Notification.VISIBILITY_PUBLIC)
                .setContentIntent(openPI)
                .addAction(new Notification.Action.Builder((Icon) null, isMuted ? "Unmute" : "Mute", mutePI).build())
                .addAction(new Notification.Action.Builder((Icon) null, "Stop", stopPI).build());

        if (Build.VERSION.SDK_INT >= 31) {
            b.setForegroundServiceBehavior(Notification.FOREGROUND_SERVICE_IMMEDIATE);
        }
        return b.build();
    }

    private void notifyObserver() {
        Observer o = observer;
        if (o != null) {
            o.onStateChanged(isRunning, isMuted, lastStatus, lastError);
        }
    }

    @Override
    public void onDestroy() {
        abandonAudioFocus();
        releaseLocks();
        if (streamer != null) streamer.stop();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}

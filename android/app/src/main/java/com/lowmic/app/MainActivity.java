package com.lowmic.app;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.PowerManager;
import android.provider.Settings;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.util.List;
import java.util.Locale;

public final class MainActivity extends Activity implements MicForegroundService.Observer {

    private static final int REQ_PERMISSIONS = 101;
    private static final String PREFS = "lowmic_prefs";

    private TextView statusBadge;
    private TextView bgBanner;
    private LinearLayout batteryCard;
    private TextView txtBatteryStatus;
    private Button btnBatteryFix;
    private Button btnWifi;
    private Button btnUsb;
    private LinearLayout wifiSection;
    private TextView usbHint;
    private EditText ipInput;
    private Button btnScan;
    private LinearLayout discoveredContainer;

    private Button btnMain;
    private Button btnMute;
    private ProgressBar meterBar;

    private TextView txtRtt;
    private TextView txtBuf;
    private TextView txtPcState;

    private Button btnTurbo;
    private Button btnBalanced;
    private Button btnStable;

    private SeekBar seekGain;
    private TextView txtGain;
    private SeekBar seekGate;
    private TextView txtGate;
    private Switch swNoiseSuppress;
    private Switch swRawMic;

    private String transport = "udp"; // "udp" or "usb"
    private String preset = "balanced";
    private int udpPort = Protocol.DEFAULT_UDP_PORT;
    private int tcpPort = Protocol.DEFAULT_TCP_PORT;
    private boolean pendingStartAfterPerm = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.activity_main);

        bindViews();
        loadPrefs();
        setupListeners();
        updateTransportUI();
        updatePresetUI();
        scanForServers();
    }

    @Override
    protected void onResume() {
        super.onResume();
        MicForegroundService.setObserver(this);
        updateBatteryOptimizationUI();
    }

    @Override
    protected void onPause() {
        super.onPause();
        MicForegroundService.setObserver(null);
    }

    private void bindViews() {
        statusBadge = findViewById(R.id.statusBadge);
        bgBanner = findViewById(R.id.bgBanner);
        batteryCard = findViewById(R.id.batteryCard);
        txtBatteryStatus = findViewById(R.id.txtBatteryStatus);
        btnBatteryFix = findViewById(R.id.btnBatteryFix);
        btnWifi = findViewById(R.id.btnWifi);
        btnUsb = findViewById(R.id.btnUsb);
        wifiSection = findViewById(R.id.wifiSection);
        usbHint = findViewById(R.id.usbHint);
        ipInput = findViewById(R.id.ipInput);
        btnScan = findViewById(R.id.btnScan);
        discoveredContainer = findViewById(R.id.discoveredContainer);

        btnMain = findViewById(R.id.btnMain);
        btnMute = findViewById(R.id.btnMute);
        meterBar = findViewById(R.id.meterBar);

        txtRtt = findViewById(R.id.txtRtt);
        txtBuf = findViewById(R.id.txtBuf);
        txtPcState = findViewById(R.id.txtPcState);

        btnTurbo = findViewById(R.id.btnTurbo);
        btnBalanced = findViewById(R.id.btnBalanced);
        btnStable = findViewById(R.id.btnStable);

        seekGain = findViewById(R.id.seekGain);
        txtGain = findViewById(R.id.txtGain);
        seekGate = findViewById(R.id.seekGate);
        txtGate = findViewById(R.id.txtGate);
        swNoiseSuppress = findViewById(R.id.swNoiseSuppress);
        swRawMic = findViewById(R.id.swRawMic);
    }

    private void loadPrefs() {
        SharedPreferences sp = getSharedPreferences(PREFS, MODE_PRIVATE);
        ipInput.setText(sp.getString("host", ""));
        transport = sp.getString("transport", "udp");
        preset = sp.getString("preset", "balanced");
        int gainPct = sp.getInt("gainPct", 100);
        int gateProgress = sp.getInt("gateProgress", 0); // 0 = Off (-90 dB), 70 = -20 dB
        swNoiseSuppress.setChecked(sp.getBoolean("ns", true));
        swRawMic.setChecked(sp.getBoolean("rawMic", false));

        seekGain.setProgress(Math.max(0, Math.min(230, gainPct - 20)));
        txtGain.setText(gainPct + "%");
        seekGate.setProgress(Math.max(0, Math.min(70, gateProgress)));
        updateGateLabel();
    }

    private void savePrefs() {
        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                .putString("host", ipInput.getText().toString().trim())
                .putString("transport", transport)
                .putString("preset", preset)
                .putInt("gainPct", currentGainPercent())
                .putInt("gateProgress", seekGate.getProgress())
                .putBoolean("ns", swNoiseSuppress.isChecked())
                .putBoolean("rawMic", swRawMic.isChecked())
                .apply();
    }

    private void setupListeners() {
        btnBatteryFix.setOnClickListener(v -> requestIgnoreBatteryOptimizations());
        btnWifi.setOnClickListener(v -> {
            transport = "udp";
            updateTransportUI();
            savePrefs();
        });
        btnUsb.setOnClickListener(v -> {
            transport = "usb";
            updateTransportUI();
            savePrefs();
        });

        btnScan.setOnClickListener(v -> scanForServers());

        btnMain.setOnClickListener(v -> {
            if (MicForegroundService.isActive()) {
                stopMicService();
            } else {
                startMicWithPermissions();
            }
        });

        btnMute.setOnClickListener(v -> {
            Intent i = new Intent(this, MicForegroundService.class)
                    .setAction(MicForegroundService.ACTION_TOGGLE_MUTE);
            startService(i);
        });

        btnTurbo.setOnClickListener(v -> selectPreset("turbo"));
        btnBalanced.setOnClickListener(v -> selectPreset("balanced"));
        btnStable.setOnClickListener(v -> selectPreset("stable"));

        seekGain.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar sb, int progress, boolean fromUser) {
                txtGain.setText(currentGainPercent() + "%");
                if (fromUser) pushLiveConfig();
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) { savePrefs(); }
        });

        seekGate.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar sb, int progress, boolean fromUser) {
                updateGateLabel();
                if (fromUser) pushLiveConfig();
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) { savePrefs(); }
        });

        swNoiseSuppress.setOnCheckedChangeListener((b, checked) -> savePrefs());
        swRawMic.setOnCheckedChangeListener((b, checked) -> {
            swNoiseSuppress.setEnabled(!checked);
            savePrefs();
        });
        swNoiseSuppress.setEnabled(!swRawMic.isChecked());
    }

    private void selectPreset(String p) {
        preset = p;
        updatePresetUI();
        savePrefs();
        pushLiveConfig();
    }

    private void updateTransportUI() {
        boolean isWifi = "udp".equals(transport);
        btnWifi.setBackgroundResource(isWifi ? R.drawable.bg_pill_active : R.drawable.bg_pill);
        btnUsb.setBackgroundResource(!isWifi ? R.drawable.bg_pill_active : R.drawable.bg_pill);
        btnWifi.setTextColor(isWifi ? 0xFF22C55E : 0xFF8B949E);
        btnUsb.setTextColor(!isWifi ? 0xFF22C55E : 0xFF8B949E);
        wifiSection.setVisibility(isWifi ? View.VISIBLE : View.GONE);
        usbHint.setVisibility(isWifi ? View.GONE : View.VISIBLE);
    }

    private void updatePresetUI() {
        setPresetStyle(btnTurbo, "turbo".equals(preset));
        setPresetStyle(btnBalanced, "balanced".equals(preset));
        setPresetStyle(btnStable, "stable".equals(preset));
    }

    private void setPresetStyle(Button btn, boolean active) {
        btn.setBackgroundResource(active ? R.drawable.bg_pill_active : R.drawable.bg_pill);
        btn.setTextColor(active ? 0xFF22C55E : 0xFF8B949E);
    }

    private int currentGainPercent() {
        return 20 + seekGain.getProgress();
    }

    private float currentGateDb() {
        int p = seekGate.getProgress();
        if (p == 0) return -96.0f;
        return -90.0f + p;
    }

    private void updateGateLabel() {
        int p = seekGate.getProgress();
        txtGate.setText(p == 0 ? "Off" : String.format(Locale.US, "%d dB", -90 + p));
    }

    private void scanForServers() {
        btnScan.setText("Scanning...");
        btnScan.setEnabled(false);
        ServerDiscovery.discoverAsync(hosts -> runOnUiThread(() -> {
            btnScan.setText("Scan LAN");
            btnScan.setEnabled(true);
            discoveredContainer.removeAllViews();

            if (hosts.isEmpty()) {
                TextView empty = new TextView(this);
                empty.setText("No Linux PC auto-detected yet — start `lowmic` on Linux or type IP above.");
                empty.setTextColor(0xFF8B949E);
                empty.setTextSize(12f);
                discoveredContainer.addView(empty);
                return;
            }

            // Auto-fill IP if input is currently blank
            if (ipInput.getText().toString().trim().isEmpty()) {
                ServerDiscovery.DiscoveredHost first = hosts.get(0);
                ipInput.setText(first.ip);
                udpPort = first.udpPort;
                tcpPort = first.tcpPort;
            }

            for (ServerDiscovery.DiscoveredHost h : hosts) {
                Button chip = new Button(this);
                chip.setText("PC: " + h.label());
                chip.setAllCaps(false);
                chip.setTextColor(0xFFF0F6FC);
                chip.setBackgroundResource(R.drawable.bg_pill_active);
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT,
                        LinearLayout.LayoutParams.WRAP_CONTENT);
                lp.topMargin = 10;
                chip.setLayoutParams(lp);
                chip.setOnClickListener(v -> {
                    ipInput.setText(h.ip);
                    udpPort = h.udpPort;
                    tcpPort = h.tcpPort;
                    savePrefs();
                    Toast.makeText(this, "Selected " + h.host, Toast.LENGTH_SHORT).show();
                });
                discoveredContainer.addView(chip);
            }
        }));
    }

    private void startMicWithPermissions() {
        boolean needMic = checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED;
        boolean needNotif = Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED;

        if (needMic || needNotif) {
            pendingStartAfterPerm = true;
            if (needMic && needNotif) {
                requestPermissions(new String[]{
                        Manifest.permission.RECORD_AUDIO,
                        Manifest.permission.POST_NOTIFICATIONS
                }, REQ_PERMISSIONS);
            } else if (needMic) {
                requestPermissions(new String[]{Manifest.permission.RECORD_AUDIO}, REQ_PERMISSIONS);
            } else {
                requestPermissions(new String[]{Manifest.permission.POST_NOTIFICATIONS}, REQ_PERMISSIONS);
            }
            return;
        }
        startMicService();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_PERMISSIONS && pendingStartAfterPerm) {
            pendingStartAfterPerm = false;
            if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) {
                startMicService();
            } else {
                Toast.makeText(this, "Microphone permission is required", Toast.LENGTH_LONG).show();
            }
        }
    }

    private void startMicService() {
        String host = ipInput.getText().toString().trim();
        if ("udp".equals(transport) && host.isEmpty()) {
            Toast.makeText(this, "Tap Scan LAN or enter your Linux PC IP first", Toast.LENGTH_SHORT).show();
            return;
        }
        savePrefs();

        Intent i = new Intent(this, MicForegroundService.class)
                .setAction(MicForegroundService.ACTION_START)
                .putExtra(MicForegroundService.EXTRA_TRANSPORT, transport)
                .putExtra(MicForegroundService.EXTRA_HOST, host)
                .putExtra(MicForegroundService.EXTRA_UDP_PORT, udpPort)
                .putExtra(MicForegroundService.EXTRA_TCP_PORT, tcpPort)
                .putExtra(MicForegroundService.EXTRA_PRESET, preset)
                .putExtra(MicForegroundService.EXTRA_GAIN, currentGainPercent() / 100.0f)
                .putExtra(MicForegroundService.EXTRA_GATE_DB, currentGateDb())
                .putExtra(MicForegroundService.EXTRA_MUTED, false)
                .putExtra(MicForegroundService.EXTRA_NS, swNoiseSuppress.isChecked())
                .putExtra(MicForegroundService.EXTRA_RAW_MIC, swRawMic.isChecked());

        if (Build.VERSION.SDK_INT >= 26) {
            startForegroundService(i);
        } else {
            startService(i);
        }
    }

    private void stopMicService() {
        Intent i = new Intent(this, MicForegroundService.class)
                .setAction(MicForegroundService.ACTION_STOP);
        startService(i);
    }

    private void pushLiveConfig() {
        if (!MicForegroundService.isActive()) return;
        Intent i = new Intent(this, MicForegroundService.class)
                .setAction(MicForegroundService.ACTION_UPDATE_CONFIG)
                .putExtra(MicForegroundService.EXTRA_PRESET, preset)
                .putExtra(MicForegroundService.EXTRA_GAIN, currentGainPercent() / 100.0f)
                .putExtra(MicForegroundService.EXTRA_GATE_DB, currentGateDb())
                .putExtra(MicForegroundService.EXTRA_MUTED, MicForegroundService.isMutedState());
        startService(i);
    }

    private void updateBatteryOptimizationUI() {
        PowerManager pm = (PowerManager) getSystemService(Context.POWER_SERVICE);
        boolean unrestricted = pm != null && pm.isIgnoringBatteryOptimizations(getPackageName());
        if (unrestricted) {
            txtBatteryStatus.setText("Screen-off & Background: Protected (Unrestricted)");
            txtBatteryStatus.setTextColor(0xFF22C55E);
            btnBatteryFix.setVisibility(View.GONE);
        } else {
            txtBatteryStatus.setText("Allow Unrestricted Battery so mic stays live with screen off");
            txtBatteryStatus.setTextColor(0xFFF59E0B);
            btnBatteryFix.setVisibility(View.VISIBLE);
        }
    }

    private void requestIgnoreBatteryOptimizations() {
        try {
            Intent i = new Intent(Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS);
            i.setData(Uri.parse("package:" + getPackageName()));
            startActivity(i);
        } catch (Exception e) {
            try {
                startActivity(new Intent(Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS));
            } catch (Exception ignored) {
                Toast.makeText(this, "Open App Info -> Battery -> Unrestricted", Toast.LENGTH_LONG).show();
            }
        }
    }

    @Override
    public void onStateChanged(boolean running, boolean muted, String status, boolean isError) {
        runOnUiThread(() -> {
            statusBadge.setText(status);
            bgBanner.setVisibility(running ? View.VISIBLE : View.GONE);
            if (running) {
                bgBanner.setText(muted
                        ? "● Running in Background (Muted) — Safe to lock screen"
                        : "● Running in Background — Safe to turn off screen or switch apps");
                bgBanner.setTextColor(muted ? 0xFFF59E0B : 0xFF22C55E);
            }
            if (isError) {
                statusBadge.setTextColor(0xFFEF4444);
            } else if (running) {
                statusBadge.setTextColor(muted ? 0xFFF59E0B : 0xFF22C55E);
            } else {
                statusBadge.setTextColor(0xFF8B949E);
            }

            btnMain.setText(running ? "STOP\nMIC" : "START\nMIC");
            btnMain.setBackgroundResource(running ? R.drawable.bg_circle_stop : R.drawable.bg_circle_start);

            btnMute.setEnabled(running);
            btnMute.setAlpha(running ? 1.0f : 0.45f);
            btnMute.setText(muted ? "Unmute Microphone" : "Mute Microphone");
            btnMute.setTextColor(muted ? 0xFFF59E0B : 0xFFF0F6FC);

            if (!running) {
                meterBar.setProgress(0);
                txtRtt.setText("--");
                txtBuf.setText("--");
                txtPcState.setText("Idle");
            }
        });
    }

    @Override
    public void onLevel(float peak) {
        int pct = Math.min(100, Math.round(peak * 135f));
        runOnUiThread(() -> meterBar.setProgress(pct));
    }

    @Override
    public void onTelemetry(int rttMs, float pcBufMs, int drops, boolean pwActive) {
        runOnUiThread(() -> {
            txtRtt.setText(rttMs + " ms");
            txtBuf.setText(String.format(Locale.US, "%.1f ms", pcBufMs));
            txtPcState.setText(pwActive ? "In Use" : "Standby");
        });
    }
}

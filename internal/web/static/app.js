const toggleBtn = document.getElementById('toggleBtn');
const muteBtn = document.getElementById('muteBtn');
const statusEl = document.getElementById('status');
const meterEl = document.getElementById('meter');
const rttEl = document.getElementById('rtt');
const bufEl = document.getElementById('buf');
const rateEl = document.getElementById('rate');
const gainSlider = document.getElementById('gainSlider');
const gainVal = document.getElementById('gainVal');
const gateSlider = document.getElementById('gateSlider');
const gateVal = document.getElementById('gateVal');
const presetLabel = document.getElementById('presetLabel');
const apkLink = document.getElementById('apkLink');

let ws = null, ctx = null, stream = null, worklet = null, wakeLock = null, pingTimer = null;
let running = false, muted = false, seq = 0, preset = 'balanced';

fetch('/api/info').then(r => r.json()).then(info => {
  if (info && info.hasApk) apkLink.style.display = 'block';
}).catch(() => {});

function sendConfig() {
  if (!ws || ws.readyState !== WebSocket.OPEN) return;
  const gain = Number(gainSlider.value) / 100;
  const gateDb = Number(gateSlider.value) <= -89 ? -96 : Number(gateSlider.value);
  ws.send(JSON.stringify({ type: 'config', preset, gain, gateDb, muted }));
}

document.querySelectorAll('.preset').forEach(btn => {
  btn.addEventListener('click', () => {
    document.querySelectorAll('.preset').forEach(b => b.classList.remove('active'));
    btn.classList.add('active');
    preset = btn.dataset.preset;
    presetLabel.textContent = btn.textContent;
    sendConfig();
  });
});

gainSlider.addEventListener('input', () => { gainVal.textContent = gainSlider.value + '%'; sendConfig(); });
gateSlider.addEventListener('input', () => {
  const v = Number(gateSlider.value);
  gateVal.textContent = v <= -89 ? 'Off' : v + ' dB';
  sendConfig();
});

muteBtn.addEventListener('click', () => {
  muted = !muted;
  muteBtn.classList.toggle('muted', muted);
  muteBtn.textContent = muted ? 'Unmute Microphone' : 'Mute Microphone';
  sendConfig();
});

toggleBtn.addEventListener('click', () => running ? stop() : start());

async function start() {
  try {
    statusEl.textContent = 'Connecting...';
    stream = await navigator.mediaDevices.getUserMedia({
      audio: { echoCancellation: false, noiseSuppression: true, autoGainControl: false, channelCount: 1, sampleRate: 48000 }
    });
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    ctx = new AudioCtx({ latencyHint: 'interactive', sampleRate: 48000 });
    await ctx.resume();
    await ctx.audioWorklet.addModule('/worklet.js');

    const proto = location.protocol === 'https:' ? 'wss://' : 'ws://';
    ws = new WebSocket(proto + location.host + '/ws');
    ws.binaryType = 'arraybuffer';

    ws.onopen = () => {
      running = true;
      toggleBtn.classList.add('live');
      toggleBtn.textContent = 'STOP MIC';
      muteBtn.disabled = false;
      statusEl.textContent = 'LIVE';
      statusEl.classList.add('live');
      rateEl.textContent = (ctx.sampleRate / 1000).toFixed(1) + ' kHz';
      ws.send(JSON.stringify({
        type: 'hello',
        sampleRate: ctx.sampleRate,
        preset,
        gain: Number(gainSlider.value) / 100,
        gateDb: Number(gateSlider.value) <= -89 ? -96 : Number(gateSlider.value),
        muted
      }));

      const src = ctx.createMediaStreamSource(stream);
      worklet = new AudioWorkletNode(ctx, 'lowmic-processor', { processorOptions: { frameSamples: 256 } });
      const zero = ctx.createGain();
      zero.gain.value = 0;
      src.connect(worklet);
      worklet.connect(zero);
      zero.connect(ctx.destination);

      worklet.port.onmessage = (e) => {
        const { pcm, peak } = e.data;
        meterEl.style.width = Math.min(100, Math.round(peak * 140)) + '%';
        if (!ws || ws.readyState !== WebSocket.OPEN) return;
        if (ws.bufferedAmount > 2048) return; // Prevent send-side bufferbloat
        const pkt = new ArrayBuffer(4 + pcm.byteLength);
        new DataView(pkt).setUint32(0, ++seq, true);
        new Uint8Array(pkt, 4).set(new Uint8Array(pcm));
        ws.send(pkt);
      };

      pingTimer = setInterval(() => {
        if (ws && ws.readyState === WebSocket.OPEN) {
          ws.send(JSON.stringify({ type: 'ping', t: Date.now() }));
        }
      }, 1000);
    };

    ws.onmessage = (e) => {
      try {
        const msg = JSON.parse(e.data);
        if (msg.type === 'pong') {
          rttEl.textContent = Math.max(1, Date.now() - msg.t) + ' ms';
          bufEl.textContent = msg.bufMs.toFixed(1) + ' ms';
        }
      } catch (_) {}
    };

    ws.onclose = () => { if (running) stop(); };
    if ('wakeLock' in navigator) {
      try { wakeLock = await navigator.wakeLock.request('screen'); } catch (_) {}
    }
  } catch (err) {
    statusEl.textContent = 'Error: ' + err.message;
    stop();
  }
}

function stop() {
  running = false;
  if (pingTimer) { clearInterval(pingTimer); pingTimer = null; }
  if (worklet) { worklet.disconnect(); worklet = null; }
  if (stream) { stream.getTracks().forEach(t => t.stop()); stream = null; }
  if (ctx) { ctx.close().catch(() => {}); ctx = null; }
  if (ws) { ws.close(); ws = null; }
  if (wakeLock) { wakeLock.release().catch(() => {}); wakeLock = null; }
  toggleBtn.classList.remove('live');
  toggleBtn.textContent = 'START MIC';
  muteBtn.disabled = true;
  meterEl.style.width = '0%';
  statusEl.textContent = 'Disconnected';
  statusEl.classList.remove('live');
}

#!/usr/bin/env python3
"""Lightweight LAN HTTP web server for quick 1-tap LowMic Android APK download."""
import hashlib
import http.server
import os
import socket
import sys

APK_PATH = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "dist", "lowmic-android.apk"
)
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8088


def get_lan_ip():
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.connect(("1.1.1.1", 80))
        ip = s.getsockname()[0]
        s.close()
        return ip
    except Exception:
        return "127.0.0.1"


def apk_meta():
    size = os.path.getsize(APK_PATH)
    h = hashlib.sha256()
    with open(APK_PATH, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return size, h.hexdigest()[:16]


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path in ("/", "/index.html"):
            size, digest = apk_meta()
            kb = size / 1024.0
            html = f"""<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width,initial-scale=1" />
  <title>Download LowMic Android</title>
  <style>
    body {{ margin:0; font-family:system-ui,-apple-system,sans-serif; background:#0d1117; color:#f0f6fc; display:flex; align-items:center; justify-content:center; min-height:100vh; padding:20px; box-sizing:border-box; }}
    .card {{ width:100%; max-width:420px; background:#161b22; border:1px solid #30363d; border-radius:20px; padding:26px; text-align:center; box-shadow:0 12px 32px rgba(0,0,0,.45); }}
    h1 {{ margin:0 0 8px; font-size:1.6rem; }}
    p {{ color:#8b949e; margin:0 0 22px; line-height:1.5; font-size:.95rem; }}
    .btn {{ display:block; background:#238636; color:#fff; text-decoration:none; font-weight:700; font-size:1.1rem; padding:16px; border-radius:14px; border:1px solid #2ea043; }}
    .btn:active {{ transform:scale(.98); }}
    .meta {{ margin-top:16px; font-size:.8rem; color:#8b949e; }}
    .steps {{ margin-top:20px; text-align:left; background:#0d1117; border-radius:12px; padding:14px; font-size:.86rem; color:#c9d1d9; line-height:1.6; }}
    code {{ background:#21262d; padding:2px 6px; border-radius:6px; color:#79c0ff; }}
  </style>
</head>
<body>
  <div class="card">
    <h1>LowMic for Android</h1>
    <p>Ultra-low-latency Linux virtual microphone over Wi-Fi (UDP) or USB.</p>
    <a class="btn" href="/lowmic-android.apk" download="lowmic-android.apk">Download APK ({kb:.1f} KB)</a>
    <div class="meta">v1.1.0 (Screen-off &amp; Background Ready) &bull; Android 8.0+ &bull; SHA256: {digest}...</div>
    <div class="steps">
      <strong>Quick Setup:</strong><br/>
      1. Tap <strong>Download APK</strong> and install it.<br/>
      2. Run <code>./lowmic</code> on your Linux PC.<br/>
      3. Open <strong>LowMic</strong> &rarr; tap <strong>Scan LAN</strong> &rarr; <strong>START MIC</strong>.
    </div>
  </div>
</body>
</html>""".encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(html)))
            self.end_headers()
            self.wfile.write(html)
        elif self.path in ("/lowmic-android.apk", "/lowmic.apk"):
            with open(APK_PATH, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/vnd.android.package-archive")
            self.send_header("Content-Disposition", 'attachment; filename="lowmic-android.apk"')
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        else:
            self.send_error(404)

    def log_message(self, fmt, *args):
        try:
            sys.stdout.write(f"[apk-web] {self.address_string()} - {fmt % args}\n")
            sys.stdout.flush()
        except OSError:
            pass


if __name__ == "__main__":
    if not os.path.isfile(APK_PATH):
        sys.stderr.write(f"APK not found: {APK_PATH}\n")
        sys.exit(1)
    ip = get_lan_ip()
    srv = http.server.ThreadingHTTPServer(("0.0.0.0", PORT), Handler)
    print(f"Serving {APK_PATH} at:")
    print(f"  http://{ip}:{PORT}/")
    print(f"  http://{ip}:{PORT}/lowmic-android.apk", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass

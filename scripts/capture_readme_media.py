"""Capture the README screenshots and GIFs from a running demo stack.

Runs in the Playwright image on the compose network, so it needs nothing
installed locally. Each part wants a fresh controller (empty history):

    docker compose up -d --build --wait
    for part in stills heal chaos; do
      docker compose restart controller && sleep 8
      docker run --rm --network fleet_fleet -v "$PWD:/work" -w /work \
          -v fleet_controller-keys:/secrets:ro --ipc=host \
          mcr.microsoft.com/playwright/python:v1.49.0-noble \
          sh -c "pip install -q --break-system-packages playwright==1.49.0 pillow &&
                 python scripts/capture_readme_media.py $part"
    done

Writes docs/images/*.png and *.gif. Breaks a node on purpose (through the
controller's own chaos API), so only run it against the demo stack.
"""

import io
import json
import socket
import sys
import threading
import time
import urllib.request

from PIL import Image
from playwright.sync_api import sync_playwright

CONTROLLER = "http://controller:8000"       # for API calls from this script
DASHBOARD = "http://localhost:8000"         # what the browser opens, as a user would
OUT = "docs/images"
KEY = open("/secrets/api_key").read().strip()
WIDTH = 1280


def api(method, path, body=None):
    req = urllib.request.Request(
        CONTROLLER + path,
        method=method,
        data=json.dumps(body).encode() if body is not None else None,
        headers={"X-API-Key": KEY, "Content-Type": "application/json"},
    )
    with urllib.request.urlopen(req, timeout=10) as r:
        return json.loads(r.read() or b"null")


def wait_until(pred, timeout=120, step=0.5):
    end = time.time() + timeout
    while time.time() < end:
        try:
            if pred():
                return True
        except OSError:   # controller restarting: URLError, reset, refused
            pass
        time.sleep(step)
    return False


def all_up():
    return all(n["status"] == "UP" for n in api("GET", "/nodes"))


def not_busy():
    return not api("GET", "/chaos")["busy"]


def forward(local_port, host, port):
    """Make localhost:<local_port> reach host:port, like the published ports
    do on a user's machine, so the page works with its real URLs."""
    srv = socket.socket()
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", local_port))
    srv.listen(64)

    def pipe(a, b):
        try:
            while data := a.recv(65536):
                b.sendall(data)
        except OSError:
            pass
        finally:
            for s in (a, b):
                try:
                    s.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass

    def serve():
        while True:
            client, _ = srv.accept()
            try:
                upstream = socket.create_connection((host, port), timeout=5)
                upstream.settimeout(None)
            except OSError:
                # Upstream not ready (e.g. just restarted): drop this one
                # connection, keep serving the rest.
                client.close()
                continue
            threading.Thread(target=pipe, args=(client, upstream), daemon=True).start()
            threading.Thread(target=pipe, args=(upstream, client), daemon=True).start()

    threading.Thread(target=serve, daemon=True).start()


def open_dashboard(p):
    forward(8000, "controller", 8000)
    forward(3001, "grafana", 3000)
    forward(9090, "prometheus", 9090)
    browser = p.chromium.launch()
    # Headless Chromium has no locale, and Grafana's app refuses to start
    # without one ("Incorrect locale information provided").
    browser.new_page = lambda _orig=browser.new_page, **kw: _orig(locale="en-US", timezone_id="UTC", **kw)
    page = browser.new_page(viewport={"width": WIDTH, "height": 900}, device_scale_factor=1)
    page.goto(DASHBOARD + "/")
    page.evaluate("k => sessionStorage.setItem('fleet_api_key', k)", KEY)
    page.reload()
    page.wait_for_selector(".node-card", timeout=20000)
    return browser, page

def frame(page, selector):
    """One GIF frame: the element, as a palette image."""
    png = page.locator(selector).screenshot()
    img = Image.open(io.BytesIO(png)).convert("RGB")
    return img


def save_gif(frames, path, ms=500, hold_last=6):
    # Panels grow as rows are added: pad every frame to the largest size so
    # nothing is cropped, on the page background colour.
    w = max(f.width for f in frames)
    h = max(f.height for f in frames)
    padded = []
    for f in frames:
        canvas = Image.new("RGB", (w, h), (13, 17, 23))
        canvas.paste(f, (0, 0))
        padded.append(canvas)
    frames = padded + [padded[-1]] * hold_last
    pal = [f.quantize(colors=128, method=Image.Quantize.MEDIANCUT) for f in frames]
    pal[0].save(path, save_all=True, append_images=pal[1:], duration=ms, loop=0, optimize=True)
    print(f"wrote {path} ({len(frames)} frames)")


def poll_frames(page, selector, seconds, every=0.5, refresh=None):
    frames = []
    end = time.time() + seconds
    while time.time() < end:
        if refresh:
            page.evaluate(refresh)
        page.wait_for_timeout(int(every * 1000))
        frames.append(frame(page, selector))
    return frames


def stills(browser, page):
    # Grafana draws a panel only once it is on screen, and a full_page
    # screenshot leaves a cross-origin iframe below the fold blank: make the
    # window as tall as the page instead.
    height = page.evaluate("() => document.documentElement.scrollHeight")
    page.set_viewport_size({"width": WIDTH, "height": height})
    page.wait_for_timeout(10000)
    page.screenshot(path=f"{OUT}/dashboard.png")
    print(f"wrote {OUT}/dashboard.png")
    g = browser.new_page(viewport={"width": WIDTH, "height": 800})
    g.goto("http://localhost:3001/d/fleet-node-overview?orgId=1&kiosk&theme=dark&from=now-15m&to=now")
    g.wait_for_timeout(8000)
    g.screenshot(path=f"{OUT}/grafana.png")
    print(f"wrote {OUT}/grafana.png")


def heal(page):
    """Kill node2's exporter and watch the fleet bring it back."""
    region = "#heal-gif-region"
    page.evaluate("""() => {
        const wrap = document.createElement('div');
        wrap.id = 'heal-gif-region';
        wrap.style.cssText = 'display:grid;gap:20px;grid-column:1 / -1';
        const fleet = document.getElementById('fleet-section');
        fleet.parentNode.insertBefore(wrap, fleet);
        wrap.appendChild(fleet);
        wrap.appendChild(document.getElementById('heal-section'));
    }""")
    frames = [frame(page, region)] * 4
    api("POST", "/chaos/experiments", {"fault": "kill-exporter", "node": "node2"})
    # Sample every 0.25 s and play at 0.4 s: a slight slow-motion, so the
    # few seconds a node is DOWN stay on screen long enough to see.
    frames += poll_frames(page, region, 7, every=0.25, refresh="() => { fetchNodes(); fetchRemediations(); }")
    save_gif(frames, f"{OUT}/self-healing.gif", ms=400, hold_last=8)
    wait_until(not_busy)


def chaos(page):
    """A whole game day, sped up."""
    page.locator("#chaos-section").scroll_into_view_if_needed()
    api("POST", "/chaos/gameday")
    frames = poll_frames(page, "#chaos-section", 40, every=1.0, refresh="() => fetchChaos()")
    wait_until(not_busy)
    page.evaluate("() => fetchChaos()")
    page.wait_for_timeout(1500)
    frames.append(frame(page, "#chaos-section"))
    save_gif(frames, f"{OUT}/chaos-gameday.gif", ms=400, hold_last=10)


def main():
    part = sys.argv[1] if len(sys.argv) > 1 else "stills"
    if not wait_until(all_up) or not wait_until(not_busy):
        sys.exit("stack is not healthy; run docker compose up first")
    with sync_playwright() as p:
        browser, page = open_dashboard(p)
        {"stills": lambda: stills(browser, page), "heal": lambda: heal(page), "chaos": lambda: chaos(page)}[part]()
        browser.close()


if __name__ == "__main__":
    main()
"""Check the preview over HTTP without touching a running user's session."""
import json
import runpy
import threading
from http.server import ThreadingHTTPServer
from pathlib import Path
from urllib.request import urlopen

root = Path(__file__).resolve().parents[1]
preview = runpy.run_path(str(root / "tools/amp-preview/real_ui_preview.py"))


def request(path, post=False):
    with urlopen(base + path, data=b"" if post else None, timeout=3) as response:
        return response.read()


with ThreadingHTTPServer(("127.0.0.1", 0), preview["Handler"]) as server:
    base = f"http://127.0.0.1:{server.server_port}"
    worker = threading.Thread(target=server.serve_forever)
    worker.start()
    try:
        for name in ("index.html", "app.js", "style.css"):
            assert request("/" + name) == (root / "esp32-backend/data" / name).read_bytes()
        request("/api/mode?tuning=1", True)
        for lf in (1, 0):
            request("/api/select?freq=1750", True)
            request(f"/api/move?cap=352&vario=606&sw=1&lf={lf}", True)
            saved = json.loads(request("/api/save?freq=1750", True))
            assert saved["saved"] and saved["lf"] == saved["plf"] == lf
            request("/api/select?freq=1725", True)
            request(f"/api/move?lf={1-lf}", True)
            state = json.loads(request("/api/select?freq=1750", True))
            assert state["lf"] == state["plf"] == lf
            assert [state[key] for key in ("cap", "vario", "sw")] == [352, 606, 1]
            table = json.loads(request("/api/table"))
            assert [1750, 352, 606, 1, 1, lf] in table[0]["points"]
            assert f"1750,352,606,1,{lf}" in request("/api/points.csv").decode()
    finally:
        server.shutdown()
        worker.join()
print("Preview HTTP tests passed")

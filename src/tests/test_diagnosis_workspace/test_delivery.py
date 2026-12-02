"""Extract the static package outside the repository and serve it with the real role."""

import json
import os
import subprocess
import sys
import tarfile
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from fixture import ROOT, Fixture, private_json


def main():
    output, node = Path(sys.argv[1]).resolve(), sys.argv[2]
    evidence = (
        ROOT
        / "evidence/diagnosis-workspace/delivery"
        / os.environ.get("FLOWSQL_TEST_RUN_ID", "local")
    )
    extracted = Path(tempfile.mkdtemp(prefix="flowsql-workspace-static-"))
    with tarfile.open(output / "flowsql-diagnosis-workspace.tar.gz") as archive:
        archive.extractall(extracted, filter="data")
    package = extracted / "diagnosis"
    assert {p.name for p in package.iterdir()} == {
        "index.html",
        "app.js",
        "style.css",
        "config.json",
        "artifacts.css",
    }
    assert "node_modules" not in (package / "index.html").read_text()

    class Host(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def do_GET(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.end_headers()
            self.wfile.write(
                (
                    "<html><body><h1>独立嵌入宿主</h1><p id='status'>等待工作台</p><script>addEventListener('message',e=>{if(e.origin==="
                    + json.dumps(direct)
                    + "&&e.source===document.querySelector('iframe').contentWindow&&e.data.type==='diagnosis-ready')document.querySelector('#status').textContent='已验证来源的工作台就绪';})</script><iframe title='独立工作台' style='width:100%;height:700px;border:0' src='"
                    + direct
                    + "/diagnosis/'></iframe></body></html>"
                ).encode()
            )

    host = ThreadingHTTPServer(("127.0.0.1", 0), Host)
    host_url = f"http://127.0.0.1:{host.server_port}"
    configuration = json.loads((package / "config.json").read_text())
    configuration["trusted_origins"] = [host_url]
    (package / "config.json").write_text(json.dumps(configuration))
    threading.Thread(target=host.serve_forever, daemon=True).start()
    try:
        with Fixture(output, evidence, package) as fixture:
            direct = fixture.url("workspace")
            with fixture.opener.open(direct + "/diagnosis/") as response:
                assert host_url in response.headers["Content-Security-Policy"]
            private = fixture.root / "delivery.json"
            private_json(private, {"direct": direct, "host": host_url})
            subprocess.run(
                [
                    node,
                    str(Path(__file__).with_name("delivery.mjs")),
                    str(private),
                    str(evidence),
                ],
                check=True,
                timeout=60,
            )
    finally:
        host.shutdown()
        host.server_close()
    print(
        "PASS extracted static package, real framework role, configuration and trusted cross-origin embedding"
    )


if __name__ == "__main__":
    main()

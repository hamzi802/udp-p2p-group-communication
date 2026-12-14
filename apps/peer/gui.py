#!/usr/bin/env python3
"""Local browser front end for the integrated C++ peer process."""

import argparse
import ipaddress
from pathlib import Path
from queue import Empty, Queue
import re
import socket
import subprocess
from threading import Thread
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import secrets
import tempfile
from threading import Lock, Timer
from time import monotonic
from urllib.parse import unquote, urlsplit
import webbrowser


ROOT = Path(__file__).resolve().parents[2]
READY = re.compile(r"Peer (\d+) listening on UDP port (\d+)")
CHAT = re.compile(r"Peer (\d+): (.*)")
TABLE = re.compile(r"(Active peers|Catalog) \((\d+)\)")
PEER_ROW = re.compile(r"(\d+) (\S+)")
FILE_ROW = re.compile(r"([0-9a-fA-F]{64}) (.+) size=(\d+) chunks=(\d+/\d+)")
MAX_INPUT_BYTES = 1152


class PeerProcess:
    def __init__(self, binary, port, data_dir, bootstrap):
        command = [str(binary), "--port", str(port), "--data-dir", str(data_dir)]
        if bootstrap:
            command += ["--bootstrap", bootstrap]
        self.lines = Queue()
        self.process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace",
            start_new_session=True,
        )
        Thread(target=self.read_output, daemon=True).start()

    def read_output(self):
        with self.process.stdout as stdout:
            for line in stdout:
                self.lines.put(line.rstrip("\r\n"))
        self.process.wait()
        self.lines.put(None)

    def send(self, line):
        if any(character in line for character in "\r\n\0") or len(line.encode("utf-8")) > MAX_INPUT_BYTES:
            raise ValueError(f"Enter one line of at most {MAX_INPUT_BYTES} UTF-8 bytes.")
        if self.process.poll() is not None:
            raise BrokenPipeError("The peer process has stopped.")
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()


class OutputTable:
    """Collect a complete /peers or /files response before replacing a table."""

    def __init__(self):
        self.kind = None
        self.rows = []
        self.expected = 0

    def feed(self, line):
        header = TABLE.fullmatch(line)
        if header:
            self.kind, count = header.groups()
            self.rows = []
            self.expected = int(count)
        elif self.kind:
            pattern = PEER_ROW if self.kind == "Active peers" else FILE_ROW
            row = pattern.fullmatch(line)
            if not row:
                return False, None
            self.rows.append(row.groups())
        else:
            return False, None
        if len(self.rows) == self.expected:
            result = (self.kind, self.rows)
            self.kind = None
            return True, result
        return True, None


WEB = Path(__file__).resolve().parent / "web"
FONTS = WEB.parent / "fonts"
ASSETS = {
    "/": (WEB / "index.html", "text/html"),
    "/style.css": (WEB / "style.css", "text/css"),
    "/app.js": (WEB / "app.js", "text/javascript"),
    "/fonts/Lato-Regular.ttf": (FONTS / "Lato-Regular.ttf", "font/ttf"),
    "/fonts/Lato-Bold.ttf": (FONTS / "Lato-Bold.ttf", "font/ttf"),
}
UPLOAD_LIMIT = 1_000_000 * 16_384


def local_ipv4_addresses():
    """Read active interface addresses without contacting another host."""
    addresses = {}
    try:
        result = subprocess.run(["ip", "-j", "-4", "address", "show", "up", "scope", "global"],
                                capture_output=True, text=True, check=True, timeout=2)
        for interface in json.loads(result.stdout):
            for entry in interface.get("addr_info", []):
                addresses[entry["local"]] = interface["ifname"]
    except (OSError, subprocess.SubprocessError, ValueError):
        try:
            for entry in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
                address = entry[4][0]
                if not ipaddress.IPv4Address(address).is_loopback:
                    addresses[address] = "Local network"
        except OSError:
            pass
    addresses["127.0.0.1"] = "This computer only"
    return sorted(addresses.items(), key=lambda item: (
        item[0] == "127.0.0.1", not item[1].startswith(("wl", "Wi-Fi")), item[1], item[0]))


class Workspace:
    def __init__(self, options):
        self.binary = options.peer_bin.resolve()
        self.defaults = {"port": options.port, "data_dir": options.data_dir, "bootstrap": options.bootstrap}
        self.lock = Lock()
        self.session = None
        self.status = "offline"
        self.peer_id = self.bound_port = None
        self.data_dir = None
        self.automatic_data_dir = Path("data/peer-gui") / f"peer-{secrets.token_hex(5)}"
        self.local_addresses = []
        self.peers, self.files = [], []
        self.chat, self.activity = deque(maxlen=150), deque(maxlen=200)
        self.sequence = 0
        self.notice = "Start a peer to join or create a group."
        self.next_refresh = 0
        self.tables = OutputTable()
        self.uploads = deque()

    def record(self, entries, text, author=None):
        self.sequence += 1
        entries.append({"id": self.sequence, "text": text, "author": author})

    def start(self, options):
        if self.session:
            raise ValueError("Leave the current peer before starting another one.")
        port = str(options.get("port", "")).strip() or "0"
        if not re.fullmatch(r"[0-9]{1,5}", port) or not 0 <= int(port) <= 65535:
            raise ValueError("Local UDP port must be between 0 and 65535.")
        data_dir = str(options.get("data_dir", ""))
        if data_dir.strip().startswith("--") or any(c in data_dir for c in "\r\n\0"):
            raise ValueError("Enter a valid data directory.")
        bootstrap = str(options.get("bootstrap", "")).strip()
        if bootstrap:
            ip, separator, remote = bootstrap.partition(":")
            if not separator or not re.fullmatch(r"[0-9]{1,5}", remote) or not 1 <= int(remote) <= 65535:
                raise ValueError("Use a bootstrap address like 127.0.0.1:4100.")
            address = ipaddress.IPv4Address(ip)
            if address.is_unspecified or address.is_multicast or int(address) == 0xffffffff:
                raise ValueError("Use a unicast IPv4 address for bootstrap.")
            bootstrap = f"{address}:{int(remote)}"
        if not self.binary.is_file():
            raise ValueError(f"Build the peer executable first. Expected {self.binary}.")
        self.data_dir = (Path(data_dir).expanduser() if data_dir.strip() else self.automatic_data_dir).resolve()
        self.local_addresses = local_ipv4_addresses()
        self.session = PeerProcess(self.binary, int(port), self.data_dir, bootstrap)
        self.status = "starting"
        self.notice = "Opening the local UDP socket…"
        self.tables = OutputTable()
        self.peers, self.files = [], []
        self.chat.clear()
        self.activity.clear()
        Thread(target=self.collect, args=(self.session,), daemon=True).start()

    def collect(self, session):
        while True:
            line = session.lines.get()
            with self.lock:
                if line is None:
                    session.process.stdin.close()
                    self.session = None
                    self.status = "offline"
                    self.peer_id = self.bound_port = None
                    self.peers, self.files = [], []
                    while self.uploads:
                        upload = self.uploads.popleft()
                        if upload is not None:
                            upload.cleanup()
                    code = session.process.returncode
                    self.notice = "Peer left the group." if code == 0 else f"Peer exited ({code}). See Activity."
                    return
                self.consume(line)

    def consume(self, line):
        if ready := READY.fullmatch(line):
            self.peer_id, self.bound_port = ready.groups()
            if self.status == "starting":
                self.status = "online"
                self.notice = f"Listening on UDP {self.bound_port}."
                self.next_refresh = 0
        elif chat := CHAT.fullmatch(line):
            self.record(self.chat, chat[2], f"Peer {chat[1]}")
            return
        handled, table = self.tables.feed(line)
        if table:
            kind, rows = table
            if kind == "Active peers":
                self.peers = [{"id": peer_id, "endpoint": endpoint} for peer_id, endpoint in rows]
            else:
                self.files = [{"id": file_id, "name": name, "size": int(size), "chunks": chunks}
                              for file_id, name, size, chunks in rows]
        if handled:
            return
        self.record(self.activity, line)
        if line.startswith(("Shared ", "Share failed:")):
            if self.uploads:
                upload = self.uploads.popleft()
                if upload is not None:
                    upload.cleanup()
            self.next_refresh = 0
        if line.startswith(("Shared ", "Share failed:", "Downloading ", "Downloaded ", "Download failed",
                            "Cannot ", "Could not queue", "No active peers", "No JOIN response", "No matching file")):
            self.notice = line

    def require_online(self):
        if self.status != "online":
            raise ValueError("Start a peer first.")
        return self.session

    def snapshot(self):
        if self.status == "online" and monotonic() >= self.next_refresh:
            self.next_refresh = monotonic() + 2.5
            try:
                self.session.send("/peers")
                self.session.send("/files")
            except OSError:
                pass
        return {"status": self.status, "notice": self.notice, "peer_id": self.peer_id,
                "port": self.bound_port, "data_dir": str(self.data_dir) if self.data_dir else None,
                "join_addresses": [{"endpoint": f"{ip}:{self.bound_port}", "interface": interface}
                                   for ip, interface in self.local_addresses] if self.bound_port else [],
                "peers": self.peers, "files": self.files, "chat": list(self.chat),
                "activity": list(self.activity), "defaults": self.defaults}

    def command(self, action, options):
        if action == "start":
            self.start(options)
            return
        if action == "leave":
            self.leave()
            return
        session = self.require_online()
        if action == "chat":
            message = str(options.get("message", ""))
            if not message.strip() or message.startswith("/"):
                raise ValueError("Enter a chat message. Use the interface buttons for peer commands.")
            session.send(message)
            self.record(self.chat, message, "You")
        elif action == "share-path":
            self.share_path(str(options.get("path", "")))
        elif action == "download":
            file_id = str(options.get("id", ""))
            if not re.fullmatch(r"[0-9a-fA-F]{64}", file_id):
                raise ValueError("Choose a file in the catalog.")
            session.send("/get " + file_id)
        elif action == "refresh":
            self.next_refresh = 0
            self.snapshot()
        else:
            raise ValueError("Unknown workspace action.")

    def share_path(self, raw_path, upload=None):
        session = self.require_online()
        if not raw_path.strip():
            raise ValueError("Enter a local file path.")
        path = Path(raw_path).expanduser().resolve()
        if not path.is_file() or str(path) != str(path).strip():
            raise ValueError("Choose an existing file whose path does not end with whitespace.")
        session.send("/share " + str(path))
        self.uploads.append(upload)

    def leave(self):
        if self.session and self.status != "leaving":
            self.status = "leaving"
            self.notice = "Leaving the group…"
            session = self.session
            try:
                session.send("/leave")
            except OSError:
                pass
            timer = Timer(3, stop_process, args=(session.process,))
            timer.daemon = True
            timer.start()


def stop_process(process):
    if process.poll() is None:
        try:
            process.kill()
        except ProcessLookupError:
            pass


class Handler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_arguments):
        pass

    def setup(self):
        super().setup()
        self.connection.settimeout(15)

    def reply(self, data, kind, status=200):
        self.send_response(status)
        self.send_header("Content-Type", kind if kind.startswith("font/") else kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy", "default-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'")
        self.end_headers()
        self.wfile.write(data)

    def json_reply(self, payload, status=200):
        self.reply(json.dumps(payload).encode(), "application/json", status)

    def authorized_host(self):
        if self.headers.get("Host") == self.server.host:
            return True
        self.json_reply({"error": "Open the exact local URL printed by the launcher."}, 403)
        return False

    def do_GET(self):
        if not self.authorized_host():
            return
        path = urlsplit(self.path).path
        if path == "/api/state":
            if self.headers.get("X-Peer-Token") != self.server.token:
                self.json_reply({"error": "Reload the workspace to reconnect."}, 403)
                return
            with self.server.workspace.lock:
                state = self.server.workspace.snapshot()
            self.json_reply(state)
        elif path in ASSETS:
            filename, kind = ASSETS[path]
            data = filename.read_bytes()
            if path == "/":
                data = data.replace(b"__PEER_TOKEN__", self.server.token.encode())
            self.reply(data, kind)
        else:
            self.send_error(404)

    def do_POST(self):
        if not self.authorized_host():
            return
        if (self.headers.get("Origin") != self.server.origin or
                self.headers.get("X-Peer-Token") != self.server.token):
            self.json_reply({"error": "Reload the workspace to reconnect."}, 403)
            return
        path = urlsplit(self.path).path
        try:
            length = int(self.headers.get("Content-Length", "-1"))
            if path == "/api/upload":
                self.upload(length)
            elif path.startswith("/api/"):
                if not 0 <= length <= 8192:
                    raise ValueError("Invalid request size.")
                options = json.loads(self.rfile.read(length))
                if not isinstance(options, dict):
                    raise ValueError("Invalid workspace settings.")
                workspace = self.server.workspace
                if path == "/api/start":
                    options = workspace.defaults | options
                with workspace.lock:
                    workspace.command(path.removeprefix("/api/"), options)
            else:
                self.send_error(404)
                return
        except (OSError, ValueError) as error:
            self.json_reply({"error": str(error)}, 400)
        else:
            self.json_reply({"ok": True})

    def upload(self, length):
        if not 0 <= length <= UPLOAD_LIMIT:
            raise ValueError("The selected file exceeds the peer's file size limit.")
        name = unquote(self.headers.get("X-Peer-Filename", ""))
        if not name or name in {".", ".."} or name.strip() != name or any(c in name for c in "/\\\r\n\0"):
            raise ValueError("The selected file has an unsupported name.")
        workspace = self.server.workspace
        with workspace.lock:
            session = workspace.require_online()
        upload = tempfile.TemporaryDirectory(prefix="peer-workspace-")
        path = Path(upload.name) / name
        try:
            with path.open("wb") as target:
                remaining = length
                while remaining:
                    chunk = self.rfile.read(min(remaining, 1024 * 1024))
                    if not chunk:
                        raise ValueError("File upload ended early.")
                    target.write(chunk)
                    remaining -= len(chunk)
            with workspace.lock:
                if workspace.session is not session:
                    raise ValueError("The peer stopped during the upload.")
                workspace.share_path(str(path), upload)
        except BaseException:
            upload.cleanup()
            raise


class WorkspaceServer(ThreadingHTTPServer):
    def __init__(self, port, workspace):
        super().__init__(("127.0.0.1", port), Handler)
        self.workspace = workspace
        self.host = f"127.0.0.1:{self.server_port}"
        self.origin = "http://" + self.host
        self.token = secrets.token_urlsafe(24)


def main():
    parser = argparse.ArgumentParser(description="Browser interface for UDP peer chat and file sharing")
    parser.add_argument("--peer-bin", type=Path, default=ROOT / "build/apps/peer/peer")
    parser.add_argument("--port", default="", help="default local UDP port (automatic when omitted)")
    parser.add_argument("--data-dir", default="", help="default peer data directory (automatic when omitted)")
    parser.add_argument("--bootstrap", default="", help="default bootstrap IPv4:port")
    parser.add_argument("--web-port", type=int, default=0, help="local browser server port (0 for automatic)")
    parser.add_argument("--no-browser", action="store_true", help="print the URL without opening a browser")
    options = parser.parse_args()
    workspace = Workspace(options)
    with WorkspaceServer(options.web_port, workspace) as server:
        print(f"Peer Workspace is ready at {server.origin}\nPress Ctrl+C to stop.", flush=True)
        if not options.no_browser:
            Thread(target=webbrowser.open, args=(server.origin,), daemon=True).start()
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            with workspace.lock:
                session = workspace.session
                workspace.leave()
            if session:
                try:
                    session.process.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    stop_process(session.process)


if __name__ == "__main__":
    main()

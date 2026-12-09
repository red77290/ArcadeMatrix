#!/usr/bin/env python3
"""
scripts/test_tools_e2e.py
Hermetic End-to-End (E2E) validation suite for ArcadeMatrix PC & Console Companion Tools.

Validates every companion script directly from an isolated unzipped `ArcadeMatrix-tools.zip`
bundle (mirroring exact end-user usage without a Git repository checkout):
  1. Standalone `ArcadeMatrix-tools.zip` packaging, UNIX permissions, LF line-endings,
     and `sh -n` / `bash -n` syntax validation across all `.sh` scripts.
  2. Live local DMD mock servers:
       - HTTP server answering `GET /api/mqtt/broker-target` (port 8080 when free)
       - Raw TCP MQTT v3.1.1 broker capturing `CONNECT` + `PUBLISH` JSON payloads
  3. `recalbox_daemon/install.sh` E2E against isolated Batocera, Recalbox, and RetroPie
     SSH sandboxes + Action 2 (Check Logs) + live Batocera ES/configgen hook & universal
     `hi2txt` (`sf2.hi`) high-score celebration (`hiscore_record`) + live RetroPie/Recalbox
     double-forked daemon & watchdog (`arcadematrix_daemon.py` + `es_state.inf`).
  4. `recalbox_daemon/install.ps1` E2E executed through real PowerShell (`pwsh`, when
     installed on the host/CI runner) in `Auto-Detect` mode (>600 KB Base64 stdin payload
     piped to `/bin/sh -s`) across Batocera, Recalbox, and RetroPie + `-Action 2` Logs,
     verifying byte-for-byte SHA-256 integrity of the 150 KB `arcadematrix_companion_sync.py`.
  5. `pixelcade_sync/pixelcade_sync.sh` & `pixelcade_sync.ps1` offline archive extraction,
     system filtering, `console` auto-inclusion, and `_catalog/*.txt` manifest parity.
  6. `gif_indexation/generate_index.sh` & `generate_index.ps1` YOKO/TATE playlist indexing,
     macOS/Windows dotfile filtering, and LF `index.txt` / `playlists.json` parity.
  7. `bdf_to_amfont/bdf_to_amfont.py` & `font_conversion/generate_fonts.py` BDF -> `AMF1`
     binary font compilation (single-file and in-place SD folder batch mode).
  8. `anim_compiler/run_gif2amanim.sh` & `run_gif2amanim.ps1` standalone multi-frame GIF ->
     `AMAN` RGB565 binary animation compilation (verifying standalone `requirements.txt`).
  9. `mugen_extractor/mugen_extractor.py` end-to-end SFFv1 + AIR + DEF character extraction
     into `.fgt` RGB565 sprites + `index.txt` / `index.json`.
 10. `recalbox_daemon/simulate_recalbox_sync.py` interactive stdin prompt, `/api/mqtt/broker-target`
     auto-discovery + `<ip>:<port>` direct fallback, single persistent TCP session (`TCP_NODELAY=1`),
     and 100 ms monotonic pacing across `cps3 -> cps2 -> cps1 -> 10 CPS1 games`.
"""

import ast
import hashlib
import http.server
import io
import json
import os
import shutil
import signal
import socket
import socketserver
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import zipfile

ROOT_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PACKAGE_TOOLS_PY = os.path.join(ROOT_DIR, "scripts", "package_tools.py")


def read_bytes(path: str) -> bytes:
    with open(path, "rb") as f:
        return f.read()


def write_bytes(path: str, data: bytes) -> None:
    with open(path, "wb") as f:
        f.write(data)


def read_text(path: str) -> str:
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def write_text(path: str, data: str) -> None:
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(data)


def find_pwsh() -> str | None:
    env_pwsh = os.environ.get("PWSH_BIN", "").strip()
    if env_pwsh and os.path.isfile(env_pwsh) and os.access(env_pwsh, os.X_OK):
        return env_pwsh
    which_pwsh = shutil.which("pwsh")
    if which_pwsh:
        return which_pwsh
    if os.path.isfile("/tmp/pwsh/pwsh") and os.access("/tmp/pwsh/pwsh", os.X_OK):
        return "/tmp/pwsh/pwsh"
    return None


PWSH_BIN = find_pwsh()


def _decode_mqtt_rem_len(sock: socket.socket) -> int | None:
    mult = 1
    val = 0
    for _ in range(4):
        b = sock.recv(1)
        if not b:
            return None
        digit = b[0]
        val += (digit & 0x7F) * mult
        if (digit & 0x80) == 0:
            return val
        mult *= 128
    return None


def _recv_exact(sock: socket.socket, n: int) -> bytes | None:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


class MiniMqttBroker:
    """Minimal thread-safe TCP MQTT v3.1.1 broker capturing all PUBLISH messages."""

    def __init__(self) -> None:
        self._srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._srv.bind(("127.0.0.1", 0))
        self.port = self._srv.getsockname()[1]
        self._srv.listen(32)
        self._stop = threading.Event()
        self._lock = threading.Lock()
        self.messages: list[tuple[str, dict | str]] = []
        self.message_times: list[float] = []
        self.connect_count: int = 0
        self._thread = threading.Thread(target=self._accept_loop, daemon=True)
        self._thread.start()

    def clear(self) -> None:
        with self._lock:
            self.messages.clear()
            self.message_times.clear()
            self.connect_count = 0

    def snapshot(self) -> list[tuple[str, dict | str]]:
        with self._lock:
            return list(self.messages)

    def snapshot_with_times(self) -> list[tuple[str, dict | str, float]]:
        with self._lock:
            return [
                (topic, payload, ts)
                for (topic, payload), ts in zip(self.messages, self.message_times)
            ]

    def wait_for(self, predicate, timeout: float = 5.0) -> dict | None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for topic, payload in self.snapshot():
                if isinstance(payload, dict) and predicate(topic, payload):
                    return payload
            time.sleep(0.05)
        return None

    def _accept_loop(self) -> None:
        self._srv.settimeout(0.2)
        while not self._stop.is_set():
            try:
                conn, _ = self._srv.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=self._client_loop, args=(conn,), daemon=True).start()

    def _client_loop(self, conn: socket.socket) -> None:
        conn.settimeout(3.0)
        try:
            while not self._stop.is_set():
                hdr = conn.recv(1)
                if not hdr:
                    break
                pkt_type = hdr[0] & 0xF0
                flags = hdr[0] & 0x0F
                rem_len = _decode_mqtt_rem_len(conn)
                if rem_len is None:
                    break
                body = _recv_exact(conn, rem_len) if rem_len > 0 else b""
                if body is None:
                    break

                if pkt_type == 0x10:  # CONNECT -> CONNACK
                    with self._lock:
                        self.connect_count += 1
                    conn.sendall(b"\x20\x02\x00\x00")
                elif pkt_type == 0x30:  # PUBLISH
                    arrived_at = time.perf_counter()
                    if len(body) < 2:
                        continue
                    tlen = struct.unpack(">H", body[:2])[0]
                    idx = 2 + tlen
                    topic = body[2:idx].decode("utf-8", errors="replace")
                    qos = (flags >> 1) & 0x03
                    pkt_id = None
                    if qos > 0:
                        if idx + 2 > len(body):
                            continue
                        pkt_id = body[idx : idx + 2]
                        idx += 2
                    raw_msg = body[idx:].decode("utf-8", errors="replace")
                    try:
                        parsed = json.loads(raw_msg)
                    except Exception:
                        parsed = raw_msg
                    with self._lock:
                        self.messages.append((topic, parsed))
                        self.message_times.append(arrived_at)
                    if qos == 1 and pkt_id is not None:
                        conn.sendall(b"\x40\x02" + pkt_id)
                elif pkt_type == 0xC0:  # PINGREQ -> PINGRESP
                    conn.sendall(b"\xd0\x00")
                elif pkt_type == 0xE0:  # DISCONNECT
                    break
        except (socket.timeout, OSError):
            pass
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def close(self) -> None:
        self._stop.set()
        try:
            self._srv.close()
        except OSError:
            pass
        self._thread.join(timeout=1.5)


class ReusableTCPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    allow_reuse_address = True
    daemon_threads = True


class MockDmdHttpServer:
    """Local HTTP server answering GET /api/mqtt/broker-target on port 8080 (or ephemeral)."""

    def __init__(self, mqtt_port: int) -> None:
        self.mqtt_port = mqtt_port
        self.requests: int = 0
        parent = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path.startswith("/api/mqtt/broker-target"):
                    parent.requests += 1
                    body = json.dumps(
                        {
                            "host": "127.0.0.1",
                            "port": parent.mqtt_port,
                            "mode": "local",
                            "sync_show_hiscores": True,
                            "sync_show_ra": True,
                            "sync_celebrate_events": True,
                        }
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Content-Type", "application/json")
                    self.send_header("Content-Length", str(len(body)))
                    self.end_headers()
                    self.wfile.write(body)
                else:
                    self.send_response(404)
                    self.end_headers()

            def log_message(self, fmt, *args):
                pass

        try:
            self._httpd = ReusableTCPServer(("127.0.0.1", 8080), Handler)
            self.port = 8080
        except OSError:
            self._httpd = ReusableTCPServer(("127.0.0.1", 0), Handler)
            self.port = self._httpd.server_address[1]

        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()

    def close(self) -> None:
        try:
            self._httpd.shutdown()
            self._httpd.server_close()
        except OSError:
            pass
        self._thread.join(timeout=1.5)


def create_mock_ssh_bin(
    bin_dir: str,
    console_root: str,
    rewrite_stdin_and_b64: bool,
    http_port: int = 8080,
) -> dict[str, str]:
    """
    Creates a mock `ssh` shell wrapper (plus an isolated helper `.py` that passes SSH argv via
    JSON file rather than `python3` `/proc/*/cmdline`, avoiding false-positive matches in the
    console's `/proc` process-table scanner!) so `install.sh` and `install.ps1` execute real
    `/bin/sh` commands hermetically inside `console_root`.
    """
    os.makedirs(bin_dir, exist_ok=True)
    os.makedirs(os.path.join(console_root, "tmp"), exist_ok=True)

    helper_py = os.path.join(bin_dir, "_mock_ssh_prep.py")
    write_text(
        helper_py,
        """import json
import os
import re
import sys

root = os.environ["AM_MOCK_CONSOLE_ROOT"]
rewrite_payload = os.environ.get("AM_MOCK_REWRITE_PAYLOAD") == "1"
http_port = os.environ.get("AM_MOCK_HTTP_PORT", "8080")
args_file, out_script_file, out_stdin_file = sys.argv[1], sys.argv[2], sys.argv[3]

with open(args_file, "r", encoding="utf-8") as af:
    args = json.load(af)

_REMAP_RE = re.compile(r"(?<![A-Za-z0-9_])(/media/fat|/recalbox|/userdata|/opt/retropie|/tmp/arcadematrix_|/tmp/am_|/tmp/es_state\\.inf|/tmp/retroarch|/tmp/ra_debug\\.log)")

def remap(text: str) -> str:
    text = _REMAP_RE.sub(lambda m: root + m.group(1), text)
    if http_port != "8080":
        text = text.replace("80 8080", f"80 {http_port}").replace("(80, 8080)", f"(80, {http_port})")
    return text

i = 0
target = None
cmd_parts = []
while i < len(args):
    a = args[i]
    if a == "--":
        i += 1
        if i < len(args):
            target = args[i]
            cmd_parts = args[i + 1 :]
        break
    if a in ("-T", "-N", "-f", "-q", "-v"):
        i += 1
        continue
    if a in ("-o", "-S", "-p", "-i", "-l", "-F"):
        i += 2
        continue
    if a == "-O":
        sys.exit(10)
    if target is None:
        target = a
    else:
        cmd_parts.append(a)
    i += 1

user = "root"
if target and "@" in target:
    user = target.split("@", 1)[0]

if os.environ.get("AM_MOCK_DENY_ROOT") == "1" and user == "root":
    sys.exit(255)

remote_cmd = " ".join(cmd_parts).strip()
if not remote_cmd or remote_cmd == "true":
    sys.exit(10)

stdin_bytes = sys.stdin.buffer.read()

if "sh -s" in remote_cmd:
    script_text = stdin_bytes.decode("utf-8", errors="surrogateescape").replace("\\r\\n", "\\n").replace("\\r", "\\n")
    out_lines = []
    in_b64 = False
    for line in script_text.splitlines(keepends=True):
        stripped = line.strip()
        if not in_b64 and "am_write_b64 " in line and "<<" in line:
            out_lines.append(remap(line))
            in_b64 = True
            continue
        if in_b64 and stripped.startswith("AM_B64_"):
            in_b64 = False
            out_lines.append(line)
            continue
        if in_b64:
            out_lines.append(line)
        else:
            out_lines.append(remap(line))
    with open(out_script_file, "wb") as sf:
        sf.write("".join(out_lines).encode("utf-8", errors="surrogateescape"))
    with open(out_stdin_file, "wb") as inf:
        inf.write(b"")
    sys.exit(0)

remapped_cmd = remap(remote_cmd)
if rewrite_payload and stdin_bytes:
    try:
        txt = stdin_bytes.decode("utf-8")
        stdin_bytes = remap(txt).encode("utf-8")
    except UnicodeDecodeError:
        pass

with open(out_script_file, "w", encoding="utf-8") as sf:
    sf.write(remapped_cmd + "\\n")
with open(out_stdin_file, "wb") as inf:
    inf.write(stdin_bytes)
sys.exit(0)
""",
    )

    ssh_sh = os.path.join(bin_dir, "ssh")
    write_text(
        ssh_sh,
        f"""#!/bin/sh
_af="{console_root}/tmp/ssh_args_$$.json"
_sf="{console_root}/tmp/ssh_cmd_$$.sh"
_if="{console_root}/tmp/ssh_in_$$.bin"
python3 -c 'import json,sys; open(sys.argv[1],"w").write(json.dumps(sys.argv[2:]))' "$_af" "$@"
python3 "{helper_py}" "$_af" "$_sf" "$_if"
_rc=$?
rm -f "$_af"
if [ "$_rc" = "10" ]; then
    rm -f "$_sf" "$_if"
    exit 0
fi
if [ "$_rc" != "0" ]; then
    rm -f "$_sf" "$_if"
    exit "$_rc"
fi
/bin/sh "$_sf" < "$_if"
_rc=$?
rm -f "$_sf" "$_if"
exit "$_rc"
""",
    )
    os.chmod(ssh_sh, 0o755)

    if rewrite_stdin_and_b64:
        b64_py = os.path.join(bin_dir, "base64")
        write_text(
            b64_py,
            """#!/usr/bin/env python3
import base64
import os
import re
import sys

root = os.environ["AM_MOCK_CONSOLE_ROOT"]
http_port = os.environ.get("AM_MOCK_HTTP_PORT", "8080")
_REMAP_RE = re.compile(r"(?<![A-Za-z0-9_])(/media/fat|/recalbox|/userdata|/opt/retropie|/tmp/arcadematrix_|/tmp/am_|/tmp/es_state\\.inf|/tmp/retroarch|/tmp/ra_debug\\.log)")

if "-d" in sys.argv[1:] or "--decode" in sys.argv[1:]:
    raw = base64.b64decode(sys.stdin.buffer.read())
    try:
        txt = raw.decode("utf-8")
        txt = _REMAP_RE.sub(lambda m: root + m.group(1), txt)
        if http_port != "8080":
            txt = txt.replace("80 8080", f"80 {http_port}").replace("(80, 8080)", f"(80, {http_port})")
        raw = txt.encode("utf-8")
    except UnicodeDecodeError:
        pass
    sys.stdout.buffer.write(raw)
else:
    encoded = base64.b64encode(sys.stdin.buffer.read())
    sys.stdout.buffer.write(encoded)
""",
        )
        os.chmod(b64_py, 0o755)

    env = os.environ.copy()
    env["PATH"] = f"{bin_dir}:{env.get('PATH', '')}"
    env["AM_MOCK_CONSOLE_ROOT"] = console_root
    env["AM_MOCK_REWRITE_PAYLOAD"] = "1" if rewrite_stdin_and_b64 else "0"
    env["AM_MOCK_HTTP_PORT"] = str(http_port)
    env["HOME"] = os.path.join(console_root, "home_client")
    os.makedirs(env["HOME"], exist_ok=True)
    env["NO_PROXY"] = "127.0.0.1,localhost"
    env["no_proxy"] = "127.0.0.1,localhost"
    return env


def stop_sandbox_daemons(console_root: str) -> None:
    """Stops any double-forked daemon and supervisor spawned inside `console_root`."""
    tmp_dir = os.path.join(console_root, "tmp")
    stop_file = os.path.join(tmp_dir, "arcadematrix_daemon.stop")
    try:
        os.makedirs(tmp_dir, exist_ok=True)
        write_text(stop_file, "stop\n")
    except OSError:
        pass

    pids: list[int] = []
    for name in ("arcadematrix_supervisor.pid", "arcadematrix_daemon.pid", "arcadematrix_mqtt_pub.pid"):
        pf = os.path.join(tmp_dir, name)
        if os.path.isfile(pf):
            try:
                val = int(read_text(pf).strip())
                if val > 1:
                    pids.append(val)
            except Exception:
                pass

    if os.path.isdir("/proc"):
        for entry in os.listdir("/proc"):
            if not entry.isdigit():
                continue
            pid = int(entry)
            if pid in (1, os.getpid()):
                continue
            try:
                cmdline = read_bytes(f"/proc/{pid}/cmdline").decode("utf-8", errors="ignore")
                if console_root in cmdline:
                    pids.append(pid)
            except OSError:
                continue

    for pid in set(pids):
        try:
            os.kill(pid, signal.SIGKILL)
        except OSError:
            pass

    deadline = time.monotonic() + 2.0
    while time.monotonic() < deadline:
        alive = False
        for pid in set(pids):
            try:
                os.kill(pid, 0)
                alive = True
            except OSError:
                pass
        if not alive:
            break
        time.sleep(0.05)


def make_sf2_hi_bytes(top_score: int, initials: str = "KEN") -> bytes:
    """Builds a valid 80-byte Street Fighter II (`sf2.hi`, 10 x 8-byte records) file."""
    def bcd4(val: int) -> bytes:
        s = f"{val:08d}"[-8:]
        return bytes(int(s[i : i + 2], 16) for i in range(0, 8, 2))

    tag = (initials.upper() + "   ")[:3].encode("ascii")
    buf = bytearray(80)
    buf[0:8] = bcd4(top_score) + tag + b"\x00"
    buf[8:16] = bcd4(max(10000, top_score // 2)) + b"RYU\x00"
    return bytes(buf)


def build_synthetic_bdf(bdf_path: str) -> None:
    """Writes a minimal valid BDF 2.1 bitmap font covering ASCII '0', '1', 'A', and space."""
    write_text(
        bdf_path,
        """STARTFONT 2.1
FONT -ArcadeMatrix-Test-Medium-R-Normal--6-60-75-75-C-40-ISO10646-1
SIZE 6 75 75
FONTBOUNDINGBOX 4 6 0 -1
STARTPROPERTIES 2
FONT_ASCENT 5
FONT_DESCENT 1
ENDPROPERTIES
CHARS 4
STARTCHAR space
ENCODING 32
SWIDTH 400 0
DWIDTH 4 0
BBX 4 6 0 -1
BITMAP
00
00
00
00
00
00
ENDCHAR
STARTCHAR zero
ENCODING 48
SWIDTH 400 0
DWIDTH 4 0
BBX 4 6 0 -1
BITMAP
60
90
90
90
60
00
ENDCHAR
STARTCHAR one
ENCODING 49
SWIDTH 400 0
DWIDTH 4 0
BBX 4 6 0 -1
BITMAP
20
60
20
20
70
00
ENDCHAR
STARTCHAR A
ENCODING 65
SWIDTH 400 0
DWIDTH 4 0
BBX 4 6 0 -1
BITMAP
60
90
F0
90
90
00
ENDCHAR
ENDFONT
""",
    )


class CompanionToolsE2ETest(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        # Place work_dir on normal disk under HOME if writable so PowerShell never warns about tmpfs drive roots
        base_tmp = ROOT_DIR if os.access(ROOT_DIR, os.W_OK) else None
        cls.work_dir = tempfile.mkdtemp(prefix=".am_tools_e2e_", dir="/tmp")
        cls.zip_path = os.path.join(cls.work_dir, "ArcadeMatrix-tools.zip")
        res = subprocess.run(
            [sys.executable, PACKAGE_TOOLS_PY, "--output", cls.zip_path],
            capture_output=True,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"package_tools.py failed:\n{res.stdout}\n{res.stderr}")

        cls.extract_root = os.path.join(cls.work_dir, "unzipped")
        with zipfile.ZipFile(cls.zip_path, "r") as zf:
            for info in zf.infolist():
                target = os.path.join(cls.extract_root, info.filename)
                os.makedirs(os.path.dirname(target), exist_ok=True)
                write_bytes(target, zf.read(info.filename))
                mode = (info.external_attr >> 16) & 0o777
                if mode:
                    os.chmod(target, mode)

        cls.tools_dir = os.path.join(cls.extract_root, "ArcadeMatrix-tools")
        cls.mqtt = MiniMqttBroker()
        cls.http = MockDmdHttpServer(cls.mqtt.port)
        _ = base_tmp

    @classmethod
    def tearDownClass(cls) -> None:
        cls.http.close()
        cls.mqtt.close()
        shutil.rmtree(cls.work_dir, ignore_errors=True)

    # ------------------------------------------------------------------
    # 1. Standalone Archive Integrity & Shell Syntax (`sh -n` / `bash -n`)
    # ------------------------------------------------------------------
    def test_01_standalone_archive_permissions_and_shell_syntax(self) -> None:
        sh_count = 0
        py_count = 0
        for root, _dirs, files in os.walk(self.tools_dir):
            for fname in sorted(files):
                fpath = os.path.join(root, fname)
                if fname.endswith((".sh", ".py")):
                    raw = read_bytes(fpath)
                    self.assertNotIn(b"\r", raw, f"CR byte found in {fpath}")
                    st_mode = os.stat(fpath).st_mode & 0o777
                    self.assertEqual(st_mode, 0o755, f"Expected 0755 on {fpath}, got {oct(st_mode)}")

                if fname.endswith(".sh"):
                    sh_count += 1
                    first_line = read_text(fpath).splitlines()[0].strip()
                    shell_bin = "/bin/sh" if first_line == "#!/bin/sh" else "bash"
                    chk = subprocess.run([shell_bin, "-n", fpath], capture_output=True, text=True)
                    self.assertEqual(chk.returncode, 0, f"{shell_bin} -n failed on {fpath}: {chk.stderr}")
                elif fname.endswith(".py"):
                    py_count += 1
                    ast.parse(read_text(fpath), filename=fpath)

        self.assertGreaterEqual(sh_count, 8)
        self.assertGreaterEqual(py_count, 6)
        self.assertTrue(os.path.isfile(os.path.join(self.tools_dir, "anim_compiler", "requirements.txt")))

    # ------------------------------------------------------------------
    # 2. Batocera Byte-Exact Transfer (`install.sh`) + Live Hook & High-Score E2E
    # ------------------------------------------------------------------
    def test_02_batocera_install_sh_byte_exact_and_live_hiscore_e2e(self) -> None:
        self.mqtt.clear()
        console_root = os.path.join(self.work_dir, "bato_sh")
        os.makedirs(os.path.join(console_root, "userdata", "system"), exist_ok=True)
        bin_dir = os.path.join(self.work_dir, "bin_bato_sh")
        env = create_mock_ssh_bin(bin_dir, console_root, rewrite_stdin_and_b64=False, http_port=self.http.port)

        install_sh = os.path.join(self.tools_dir, "recalbox_daemon", "install.sh")
        res = subprocess.run(
            ["bash", install_sh],
            input="10.0.0.11\n1\n127.0.0.1\n1\n\n\n",
            capture_output=True,
            text=True,
            env=env,
            timeout=20,
        )
        self.assertEqual(res.returncode, 0, f"install.sh Batocera failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("Console identified as: batocera", res.stdout)
        self.assertIn("DMD /api/mqtt/broker-target ->", res.stdout)

        src_comp = os.path.join(self.tools_dir, "recalbox_daemon", "arcadematrix_companion_sync.py")
        expected_comp = (
            read_text(src_comp)
            .replace("{{DMD_HOST}}", "127.0.0.1")
            .replace("{{BROKER}}", "127.0.0.1")
            .replace("{{TOPIC}}", "system/playing/batocera")
            .encode("utf-8")
        )
        deployed_comp_path = os.path.join(
            console_root, "userdata", "system", "scripts", "arcadematrix_companion_sync.py"
        )
        deployed_comp = read_bytes(deployed_comp_path)
        self.assertEqual(
            hashlib.sha256(deployed_comp).hexdigest(),
            hashlib.sha256(expected_comp).hexdigest(),
            "Deployed Batocera arcadematrix_companion_sync.py is not byte-identical!",
        )
        self.assertGreater(len(deployed_comp), 140_000)

        for evt in ("game-selected", "system-selected", "game-start", "game-end"):
            wrapper = os.path.join(
                console_root,
                "userdata",
                "system",
                "configs",
                "emulationstation",
                "scripts",
                evt,
                "arcadematrix_mqtt.sh",
            )
            self.assertTrue(os.access(wrapper, os.X_OK), f"Missing ES wrapper {wrapper}")

        # Execute the deployed Batocera hook LIVE inside console_root
        import re as _re
        _remap_re = _re.compile(r"(?<![A-Za-z0-9_])(/recalbox|/userdata|/opt/retropie|/tmp/arcadematrix_|/tmp/am_|/tmp/es_state\.inf|/tmp/retroarch)")
        hook_path = os.path.join(console_root, "userdata", "system", "scripts", "arcadematrix_mqtt.sh")
        for p in (hook_path, deployed_comp_path):
            txt = _remap_re.sub(lambda m: console_root + m.group(1), read_text(p))
            if self.http.port != 8080:
                txt = txt.replace("80 8080", f"80 {self.http.port}").replace("(80, 8080)", f"(80, {self.http.port})")
            write_text(p, txt)

        hi_dir = os.path.join(console_root, "userdata", "saves", "mame", "mame0278", "hiscore")
        rom_dir = os.path.join(console_root, "userdata", "roms", "mame")
        os.makedirs(hi_dir, exist_ok=True)
        os.makedirs(rom_dir, exist_ok=True)
        hi_file = os.path.join(hi_dir, "sf2.hi")
        rom_file = os.path.join(rom_dir, "sf2.zip")
        write_bytes(rom_file, b"PK\x05\x06" + b"\x00" * 18)
        write_bytes(hi_file, make_sf2_hi_bytes(50000, "RYU"))

        try:
            subprocess.run(["/bin/sh", hook_path, "system-selected", "mame"], env=env, check=True, timeout=5)
            browsing_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/batocera" and p.get("status") == "browsing" and p.get("system") == "mame"
            )
            self.assertIsNotNone(browsing_evt, f"Missing Batocera browsing MQTT event; got {self.mqtt.snapshot()}")

            subprocess.run(
                ["/bin/sh", hook_path, "gameStart", "mame", "libretro", "mame0278", rom_file],
                env=env,
                check=True,
                timeout=5,
            )
            playing_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/batocera" and p.get("status") == "playing" and p.get("game") == "sf2"
            )
            self.assertIsNotNone(playing_evt, f"Missing Batocera playing MQTT event; got {self.mqtt.snapshot()}")

            meta_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/batocera" and p.get("status") == "sync_meta" and p.get("game") == "sf2"
            )
            self.assertIsNotNone(meta_evt, f"Missing Batocera sync_meta MQTT event; got {self.mqtt.snapshot()}")
            self.assertEqual(meta_evt["hiscores"][0]["score"], "50,000")
            self.assertEqual(meta_evt["hiscores"][0]["tag"], "RYU")
            self.assertEqual(meta_evt["hiscores"][0]["rank"], 1)

            time.sleep(0.05)
            write_bytes(hi_file, make_sf2_hi_bytes(950000, "KEN"))
            subprocess.run(["/bin/sh", hook_path, "gameStop"], env=env, check=True, timeout=5)

            stopped_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/batocera" and p.get("status") == "stopped"
            )
            self.assertIsNotNone(stopped_evt, "Missing Batocera stopped MQTT event")

            rec_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/batocera"
                and p.get("status") == "celebrate"
                and p.get("kind") == "highscore"
            )
            self.assertIsNotNone(rec_evt, f"Missing celebrate highscore event; got {self.mqtt.snapshot()}")
            self.assertEqual(rec_evt["score"], "950,000")
            self.assertEqual(rec_evt["tag"], "KEN")
            self.assertEqual(rec_evt["rank"], 1)
        finally:
            stop_sandbox_daemons(console_root)

    # ------------------------------------------------------------------
    # 3. Recalbox & RetroPie Live Daemon + Watchdog (`install.sh` + Action 2 Logs)
    # ------------------------------------------------------------------
    def test_03_recalbox_and_retropie_install_sh_live_daemon_and_logs(self) -> None:
        install_sh = os.path.join(self.tools_dir, "recalbox_daemon", "install.sh")

        # --- 3A. Recalbox Auto-Detect + Live Daemon Startup + Virtual Arcade + Action 2 Check Logs ---
        rb_root = os.path.join(self.work_dir, "recalbox_sh")
        os.makedirs(os.path.join(rb_root, "recalbox", "share"), exist_ok=True)
        rb_bin = os.path.join(self.work_dir, "bin_rb_sh")
        rb_env = create_mock_ssh_bin(rb_bin, rb_root, rewrite_stdin_and_b64=True, http_port=self.http.port)

        try:
            self.mqtt.clear()
            res = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.12\n1\n127.0.0.1\n1\n\n\n",
                capture_output=True,
                text=True,
                env=rb_env,
                timeout=25,
            )
            self.assertEqual(res.returncode, 0, f"install.sh Recalbox failed:\n{res.stdout}\n{res.stderr}")
            self.assertIn("Console identified as: recalbox", res.stdout)
            self.assertIn("Daemon PID", res.stdout)

            es_inf = os.path.join(rb_root, "tmp", "es_state.inf")
            write_text(es_inf, "State=browsing\nAction=systembrowsing\nSystemId=neogeo\nGamePath=\nGame=\n")

            rb_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/recalbox" and p.get("status") == "browsing" and p.get("system") == "neogeo"
            )
            self.assertIsNotNone(rb_evt, f"Live Recalbox daemon did not publish browsing event; got {self.mqtt.snapshot()}")

            # Non-regression: Virtual Arcade sub-system (`ActionData=cps1`) browsing -> playing -> rundemo -> stopped
            write_text(
                es_inf,
                "State=browsing\nAction=gamelistbrowsing\nSystemId=arcade\nActionData=cps1\n"
                "GamePath=/recalbox/share/roms/fbneo/1941.zip\nGame=1941: Counter Attack\n",
            )
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/recalbox"
                    and p.get("status") == "browsing"
                    and p.get("system") == "cps1"
                    and p.get("game") == "1941"
                    and p.get("title") == "1941: Counter Attack"
                ),
                f"Recalbox virtual arcade browsing regression: {self.mqtt.snapshot()}",
            )

            write_text(
                es_inf,
                "State=playing\nAction=rungame\nSystemId=arcade\nActionData=cps1\n"
                "GamePath=/recalbox/share/roms/fbneo/1941.zip\nGame=1941: Counter Attack\n",
            )
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/recalbox"
                    and p.get("status") == "playing"
                    and p.get("system") == "cps1"
                    and p.get("game") == "1941"
                ),
                f"Recalbox playing regression: {self.mqtt.snapshot()}",
            )

            write_text(es_inf, "State=stopped\nAction=endgame\nSystemId=\nGamePath=\nGame=\n")
            self.assertIsNotNone(
                self.mqtt.wait_for(lambda t, p: t == "system/playing/recalbox" and p.get("status") == "stopped"),
                f"Recalbox stopped regression: {self.mqtt.snapshot()}",
            )

            log_res = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.12\n2\n1\n\n\n",
                capture_output=True,
                text=True,
                env=rb_env,
                timeout=15,
            )
            self.assertEqual(log_res.returncode, 0, f"install.sh Action 2 failed:\n{log_res.stdout}\n{log_res.stderr}")
            self.assertIn("PUB ok", log_res.stdout)
        finally:
            stop_sandbox_daemons(rb_root)

        # --- 3B. RetroPie Auto-Detect (root denied -> fallback 'pi') + ES/runcommand Hooks ---
        rp_root = os.path.join(self.work_dir, "retropie_sh")
        os.makedirs(os.path.join(rp_root, "opt", "retropie", "configs", "all"), exist_ok=True)
        rp_bin = os.path.join(self.work_dir, "bin_rp_sh")
        rp_env = create_mock_ssh_bin(rp_bin, rp_root, rewrite_stdin_and_b64=True, http_port=self.http.port)
        rp_env["AM_MOCK_DENY_ROOT"] = "1"

        try:
            self.mqtt.clear()
            res = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.13\n1\n127.0.0.1\n1\n\n\n",
                capture_output=True,
                text=True,
                env=rp_env,
                timeout=25,
            )
            self.assertEqual(res.returncode, 0, f"install.sh RetroPie failed:\n{res.stdout}\n{res.stderr}")
            self.assertIn("Console identified as: retropie (User: pi)", res.stdout)
            self.assertIn("RetroPie Daemon PID", res.stdout)

            sys_sel = os.path.join(
                rp_root, "opt", "retropie", "configs", "all", "emulationstation", "scripts", "system-select", "arcadematrix_es.sh"
            )
            game_sel = os.path.join(
                rp_root, "opt", "retropie", "configs", "all", "emulationstation", "scripts", "game-select", "arcadematrix_es.sh"
            )
            subprocess.run(["/bin/sh", sys_sel, "snes"], check=True)
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/retropie"
                    and p.get("status") == "browsing"
                    and p.get("system") == "snes"
                    and p.get("type") == "system"
                ),
                f"RetroPie system-select hook failed: {self.mqtt.snapshot()}",
            )

            subprocess.run(
                ["/bin/sh", game_sel, "snes", "/home/pi/RetroPie/roms/snes/smw.sfc", "Super Mario World"],
                check=True,
            )
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/retropie"
                    and p.get("status") == "browsing"
                    and p.get("system") == "snes"
                    and p.get("game") == "smw"
                    and p.get("title") == "Super Mario World"
                ),
                f"RetroPie game-select hook failed: {self.mqtt.snapshot()}",
            )

            onstart = os.path.join(rp_root, "opt", "retropie", "configs", "all", "runcommand-onstart.sh")
            onend = os.path.join(rp_root, "opt", "retropie", "configs", "all", "runcommand-onend.sh")
            subprocess.run(["/bin/sh", onstart, "arcade", "lr-fbneo", "/home/pi/RetroPie/roms/arcade/pacman.zip"], check=True)

            rp_play = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/retropie" and p.get("status") == "playing" and p.get("game") == "pacman"
            )
            self.assertIsNotNone(rp_play, f"RetroPie runcommand-onstart did not trigger playing MQTT; got {self.mqtt.snapshot()}")

            subprocess.run(["/bin/sh", onend], check=True)
            rp_stop = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/retropie" and p.get("status") == "stopped"
            )
            self.assertIsNotNone(rp_stop, "RetroPie runcommand-onend did not trigger stopped MQTT")
        finally:
            stop_sandbox_daemons(rp_root)

    # ------------------------------------------------------------------
    # 4. PowerShell `install.ps1` E2E (>600 KB Base64 Auto-Detect Payload)
    # ------------------------------------------------------------------
    def test_04_install_ps1_powershell_e2e_all_consoles(self) -> None:
        if not PWSH_BIN:
            self.skipTest("pwsh not installed on this host")

        install_ps1 = os.path.join(self.tools_dir, "recalbox_daemon", "install.ps1")

        # --- 4A. Batocera via install.ps1 Auto-Detect (exact byte-for-byte SHA-256 check!) ---
        bato_root = os.path.join(self.work_dir, "bato_ps1")
        os.makedirs(os.path.join(bato_root, "userdata", "system"), exist_ok=True)
        bato_bin = os.path.join(self.work_dir, "bin_bato_ps1")
        bato_env = create_mock_ssh_bin(bato_bin, bato_root, rewrite_stdin_and_b64=False, http_port=self.http.port)

        res = subprocess.run(
            [
                PWSH_BIN,
                "-NoLogo",
                "-NoProfile",
                "-NonInteractive",
                "-File",
                install_ps1,
                "-TargetIp",
                "http://10.0.0.21:80/",
                "-Action",
                "1",
                "-DmdIp",
                "http://127.0.0.1:8080/",
                "-OsChoice",
                "1",
            ],
            cwd=ROOT_DIR,
            capture_output=True,
            text=True,
            env=bato_env,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"install.ps1 Batocera failed:\n{res.stdout}\n{res.stderr}")
        self.assertIn("Done! batocera one-shot hooks installed", res.stdout)

        src_comp = os.path.join(self.tools_dir, "recalbox_daemon", "arcadematrix_companion_sync.py")
        expected_comp = (
            read_text(src_comp)
            .replace("{{DMD_HOST}}", "127.0.0.1")
            .replace("{{BROKER}}", "127.0.0.1")
            .replace("{{TOPIC}}", "system/playing/batocera")
            .encode("utf-8")
        )
        deployed_comp = read_bytes(
            os.path.join(bato_root, "userdata", "system", "scripts", "arcadematrix_companion_sync.py")
        )
        self.assertEqual(
            hashlib.sha256(deployed_comp).hexdigest(),
            hashlib.sha256(expected_comp).hexdigest(),
            "install.ps1 Base64 transfer corrupted 150 KB arcadematrix_companion_sync.py!",
        )

        # --- 4B. Recalbox + RetroPie (root -> pi fallback) + MiSTer FPGA + Action 2 Check Logs ---
        for sys_name, rel_marker, deny_root, os_choices in (
            ("recalbox", os.path.join("recalbox", "share"), False, ("1",)),
            ("retropie", os.path.join("opt", "retropie", "configs", "all"), True, ("1",)),
            ("mister", os.path.join("media", "fat", "_Arcade"), False, ("1", "5")),
        ):
            for os_choice in os_choices:
                c_root = os.path.join(self.work_dir, f"{sys_name}_ps1_{os_choice}")
                os.makedirs(os.path.join(c_root, rel_marker), exist_ok=True)
                c_bin = os.path.join(self.work_dir, f"bin_{sys_name}_ps1_{os_choice}")
                c_env = create_mock_ssh_bin(c_bin, c_root, rewrite_stdin_and_b64=True, http_port=self.http.port)
                if deny_root:
                    c_env["AM_MOCK_DENY_ROOT"] = "1"

                try:
                    r_ins = subprocess.run(
                        [
                            PWSH_BIN,
                            "-NoLogo",
                            "-NoProfile",
                            "-NonInteractive",
                            "-File",
                            install_ps1,
                            "-TargetIp",
                            "10.0.0.22",
                            "-Action",
                            "1",
                            "-DmdIp",
                            "127.0.0.1",
                            "-OsChoice",
                            os_choice,
                        ],
                        cwd=ROOT_DIR,
                        capture_output=True,
                        text=True,
                        env=c_env,
                        timeout=35,
                    )
                    self.assertEqual(
                        r_ins.returncode,
                        0,
                        f"install.ps1 {sys_name} (OsChoice={os_choice}) failed:\n{r_ins.stdout}\n{r_ins.stderr}",
                    )
                    self.assertIn(f"Done! {sys_name} is configured", r_ins.stdout)

                    r_log = subprocess.run(
                        [
                            PWSH_BIN,
                            "-NoLogo",
                            "-NoProfile",
                            "-NonInteractive",
                            "-File",
                            install_ps1,
                            "-TargetIp",
                            "10.0.0.22",
                            "-Action",
                            "2",
                            "-OsChoice",
                            os_choice,
                        ],
                        cwd=ROOT_DIR,
                        capture_output=True,
                        text=True,
                        env=c_env,
                        timeout=20,
                    )
                    self.assertEqual(r_log.returncode, 0, f"install.ps1 Action 2 {sys_name} failed:\n{r_log.stdout}")
                    self.assertIn(f"Detected: {sys_name}", r_log.stdout)
                finally:
                    stop_sandbox_daemons(c_root)

    # ------------------------------------------------------------------
    # 5. `pixelcade_sync.sh` & `pixelcade_sync.ps1` Offline Zip Parity
    # ------------------------------------------------------------------
    def test_05_pixelcade_sync_sh_and_ps1_parity(self) -> None:
        mock_zip = os.path.join(self.work_dir, "mock_pixelcade.zip")
        with zipfile.ZipFile(mock_zip, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.writestr("pixelcade-master/console.csv", "megadrive,genesis\n")
            zf.writestr("pixelcade-master/mame/pacman.png", b"\x89PNG\r\n\x1a\nPACMAN")
            zf.writestr("pixelcade-master/mame/sf2.gif", b"GIF89aSF2")
            zf.writestr("pixelcade-master/snes/smw.png", b"\x89PNG\r\n\x1a\nSMW")
            zf.writestr("pixelcade-master/genesis/sonic.png", b"\x89PNG\r\n\x1a\nSONIC")
            zf.writestr("pixelcade-master/megadrive/jp_only.png", b"\x89PNG\r\n\x1a\nMDJP")
            zf.writestr("pixelcade-master/psx/sotn.png", b"\x89PNG\r\n\x1a\nSOTN")
            zf.writestr("pixelcade-master/nintendo_switch/Pokemon Let’s Go Pikachu.png", b"\x89PNG\r\n\x1a\nPIKA")
            zf.writestr("pixelcade-master/console/mame.png", b"\x89PNG\r\n\x1a\nCONSOLE_MAME")
            zf.writestr("pixelcade-master/_catalog/_folders.txt", "console\ngenesis\nmame\nmegadrive\nnintendo_switch\npsx\nsnes\n")
            zf.writestr("pixelcade-master/_catalog/mame.txt", "pacman.png\nsf2.gif\n")
            zf.writestr("pixelcade-master/_catalog/snes.txt", "smw.png\n")
            zf.writestr("pixelcade-master/_catalog/genesis.txt", "sonic.png\n")
            zf.writestr("pixelcade-master/_catalog/megadrive.txt", "jp_only.png\n")
            zf.writestr("pixelcade-master/_catalog/psx.txt", "sotn.png\n")
            zf.writestr("pixelcade-master/_catalog/nintendo_switch.txt", "Pokemon Let’s Go Pikachu.png\n")
            zf.writestr("pixelcade-master/scripts/generate_catalog.py", "# ignored\n")

        dest_sh = os.path.join(self.work_dir, "px_out_sh")
        px_sh = os.path.join(self.tools_dir, "pixelcade_sync", "pixelcade_sync.sh")
        env = os.environ.copy()
        env["LOCAL_ZIP"] = mock_zip
        env["DEST"] = dest_sh
        r_sh = subprocess.run(
            ["bash", px_sh, "megadrive,fbneo,ps1,switch"],
            capture_output=True,
            text=True,
            env=env,
            timeout=15,
        )
        self.assertEqual(r_sh.returncode, 0, f"pixelcade_sync.sh failed:\n{r_sh.stdout}\n{r_sh.stderr}")

        def collect_rel_files(base: str) -> set[str]:
            out = set()
            for r, _ds, fs in os.walk(base):
                for fn in fs:
                    out.add(os.path.relpath(os.path.join(r, fn), base).replace(os.sep, "/"))
            return out

        expected_files = {
            "console.csv",
            "mame/pacman.png",
            "mame/sf2.gif",
            "genesis/sonic.png",
            "megadrive/jp_only.png",
            "psx/sotn.png",
            "nintendo_switch/Pokemon Let’s Go Pikachu.png",
            "console/mame.png",
            "_catalog/_folders.txt",
            "_catalog/mame.txt",
            "_catalog/genesis.txt",
            "_catalog/megadrive.txt",
            "_catalog/psx.txt",
            "_catalog/nintendo_switch.txt",
        }
        self.assertEqual(collect_rel_files(dest_sh), expected_files)

        # Also verify the non-Python shell fallback path (`ditto` on macOS / `unzip` on Linux)
        dest_sh_fb = os.path.join(self.work_dir, "px_out_sh_fallback")
        env_fb = env.copy()
        env_fb["DEST"] = dest_sh_fb
        env_fb["AM_FORCE_UNZIP_FALLBACK"] = "1"
        r_fb = subprocess.run(
            ["bash", px_sh, "megadrive,fbneo,ps1,switch"],
            capture_output=True,
            text=True,
            env=env_fb,
            timeout=15,
        )
        self.assertEqual(r_fb.returncode, 0, f"pixelcade_sync.sh fallback failed:\n{r_fb.stdout}\n{r_fb.stderr}")
        self.assertEqual(collect_rel_files(dest_sh_fb), expected_files)

        if PWSH_BIN:
            dest_ps1 = os.path.join(self.work_dir, "px_out_ps1")
            px_ps1 = os.path.join(self.tools_dir, "pixelcade_sync", "pixelcade_sync.ps1")
            r_ps1 = subprocess.run(
                [
                    PWSH_BIN,
                    "-NoLogo",
                    "-NoProfile",
                    "-NonInteractive",
                    "-File",
                    px_ps1,
                    "-ZipPath",
                    mock_zip,
                    "-Dest",
                    dest_ps1,
                    "-Systems",
                    "megadrive,fbneo,ps1,switch",
                ],
                cwd=ROOT_DIR,
                capture_output=True,
                text=True,
                timeout=20,
            )
            self.assertEqual(r_ps1.returncode, 0, f"pixelcade_sync.ps1 failed:\n{r_ps1.stdout}\n{r_ps1.stderr}")
            self.assertEqual(collect_rel_files(dest_ps1), expected_files)

    # ------------------------------------------------------------------
    # 6. `generate_index.sh` & `generate_index.ps1` Parity & Junk Filtering
    # ------------------------------------------------------------------
    def test_06_gif_indexation_sh_and_ps1_parity(self) -> None:
        def seed_sd(sd_root: str) -> None:
            os.makedirs(os.path.join(sd_root, "gifs", "arcade"), exist_ok=True)
            os.makedirs(os.path.join(sd_root, "gifs", ".Spotlight-V100"), exist_ok=True)
            os.makedirs(os.path.join(sd_root, "gifs_tate", "shmups"), exist_ok=True)
            write_bytes(os.path.join(sd_root, "gifs", "arcade", "pacman.gif"), b"GIF89a")
            write_bytes(os.path.join(sd_root, "gifs", "arcade", "sf2.png"), b"\x89PNG")
            write_bytes(os.path.join(sd_root, "gifs", "arcade", "._pacman.gif"), b"appledouble")
            write_bytes(os.path.join(sd_root, "gifs", "arcade", "readme.txt"), b"ignore")
            write_bytes(os.path.join(sd_root, "gifs", ".Spotlight-V100", "junk.gif"), b"GIF89a")
            write_bytes(os.path.join(sd_root, "gifs_tate", "shmups", "ikaruga.gif"), b"GIF89a")

        sd_sh = os.path.join(self.work_dir, "sd_idx_sh")
        seed_sd(sd_sh)
        gen_sh = os.path.join(self.tools_dir, "gif_indexation", "generate_index.sh")
        r_sh = subprocess.run(["bash", gen_sh, sd_sh], capture_output=True, text=True, timeout=10)
        self.assertEqual(r_sh.returncode, 0, f"generate_index.sh failed:\n{r_sh.stdout}\n{r_sh.stderr}")

        pl_yoko = json.loads(read_text(os.path.join(sd_sh, "gifs", "playlists.json")))
        pl_tate = json.loads(read_text(os.path.join(sd_sh, "gifs_tate", "playlists.json")))
        self.assertEqual(pl_yoko, {"arcade": {"path": "/gifs/arcade", "count": 2}})
        self.assertEqual(pl_tate, {"shmups": {"path": "/gifs_tate/shmups", "count": 1}})
        idx_raw = read_bytes(os.path.join(sd_sh, "gifs", "arcade", "index.txt"))
        self.assertNotIn(b"\r", idx_raw)
        self.assertEqual(sorted(idx_raw.decode("utf-8").splitlines()), ["pacman.gif", "sf2.png"])

        if PWSH_BIN:
            sd_ps1 = os.path.join(self.work_dir, "sd_idx_ps1")
            seed_sd(sd_ps1)
            gen_ps1 = os.path.join(self.tools_dir, "gif_indexation", "generate_index.ps1")
            r_ps1 = subprocess.run(
                [PWSH_BIN, "-NoLogo", "-NoProfile", "-NonInteractive", "-File", gen_ps1, "-Path", sd_ps1],
                cwd=ROOT_DIR,
                capture_output=True,
                text=True,
                timeout=15,
            )
            self.assertEqual(r_ps1.returncode, 0, f"generate_index.ps1 failed:\n{r_ps1.stdout}\n{r_ps1.stderr}")
            pl_yoko_ps1 = json.loads(read_text(os.path.join(sd_ps1, "gifs", "playlists.json")))
            self.assertEqual(pl_yoko_ps1, pl_yoko)
            idx_ps1 = read_bytes(os.path.join(sd_ps1, "gifs", "arcade", "index.txt"))
            self.assertNotIn(b"\r", idx_ps1)
            self.assertEqual(idx_ps1.decode("utf-8").splitlines(), ["pacman.gif", "sf2.png"])

    # ------------------------------------------------------------------
    # 7. Font Converters (`bdf_to_amfont.py` & `font_conversion/generate_fonts.py`)
    # ------------------------------------------------------------------
    def test_07_bdf_to_amfont_and_batch_generate_fonts(self) -> None:
        sd_fonts = os.path.join(self.work_dir, "sd_fonts", "fonts")
        os.makedirs(sd_fonts, exist_ok=True)
        bdf_single = os.path.join(self.work_dir, "single.bdf")
        amf_single = os.path.join(self.work_dir, "single.amf")
        build_synthetic_bdf(bdf_single)

        bdf_py = os.path.join(self.tools_dir, "bdf_to_amfont", "bdf_to_amfont.py")
        r1 = subprocess.run([sys.executable, bdf_py, bdf_single, amf_single], capture_output=True, text=True)
        self.assertEqual(r1.returncode, 0, f"bdf_to_amfont.py failed:\n{r1.stderr}")
        raw_amf = read_bytes(amf_single)
        self.assertEqual(raw_amf[:4], b"AMF1")

        bdf_in_sd = os.path.join(sd_fonts, "retro6.bdf")
        build_synthetic_bdf(bdf_in_sd)
        gen_fonts_py = os.path.join(self.tools_dir, "font_conversion", "generate_fonts.py")
        r2 = subprocess.run(
            [sys.executable, gen_fonts_py, os.path.dirname(sd_fonts)], capture_output=True, text=True
        )
        self.assertEqual(r2.returncode, 0, f"generate_fonts.py failed:\n{r2.stdout}\n{r2.stderr}")
        amf_in_sd = os.path.join(sd_fonts, "retro6.amf")
        self.assertTrue(os.path.isfile(amf_in_sd))
        self.assertFalse(os.path.exists(bdf_in_sd), "Source .bdf should be cleaned up after .amf generation")
        self.assertEqual(read_bytes(amf_in_sd), raw_amf)

    # ------------------------------------------------------------------
    # 8. Standalone Animation Compiler (`run_gif2amanim.sh` & `run_gif2amanim.ps1`)
    #    & MUGEN Character Extractor (`mugen_extractor.py`)
    # ------------------------------------------------------------------
    def test_08_standalone_anim_compiler_and_mugen_extractor(self) -> None:
        try:
            from PIL import Image
        except ImportError:
            self.skipTest("Pillow not installed in test Python environment")

        gif_path = os.path.join(self.work_dir, "spin.gif")
        frames = []
        for idx, col in enumerate(((255, 0, 0), (0, 255, 0), (0, 0, 255))):
            im = Image.new("RGB", (16, 16), (0, 0, 0))
            for xy in range(4 + idx, 12):
                im.putpixel((xy, xy), col)
            frames.append(im)
        frames[0].save(gif_path, save_all=True, append_images=frames[1:], duration=50, loop=0)

        out_sh = os.path.join(self.work_dir, "spin_sh.amanim")
        run_sh = os.path.join(self.tools_dir, "anim_compiler", "run_gif2amanim.sh")
        r_sh = subprocess.run(["bash", run_sh, gif_path, out_sh, "--fps", "25"], capture_output=True, text=True, timeout=30)
        self.assertEqual(r_sh.returncode, 0, f"run_gif2amanim.sh failed:\n{r_sh.stdout}\n{r_sh.stderr}")
        hdr = read_bytes(out_sh)[:14]
        magic, ver, w, h, fcnt, fps, _pal = struct.unpack("<4sBHHHBH", hdr)
        self.assertEqual((magic, ver, w, h, fcnt, fps), (b"AMAN", 1, 16, 16, 3, 25))

        if PWSH_BIN:
            out_ps1 = os.path.join(self.work_dir, "spin_ps1.amanim")
            run_ps1 = os.path.join(self.tools_dir, "anim_compiler", "run_gif2amanim.ps1")
            r_ps1 = subprocess.run(
                [PWSH_BIN, "-NoLogo", "-NoProfile", "-NonInteractive", "-File", run_ps1, gif_path, out_ps1, "--fps", "25"],
                cwd=ROOT_DIR,
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(r_ps1.returncode, 0, f"run_gif2amanim.ps1 failed:\n{r_ps1.stdout}\n{r_ps1.stderr}")
            self.assertEqual(read_bytes(out_ps1), read_bytes(out_sh))

        chars_root = os.path.join(self.work_dir, "chars")
        char_dir = os.path.join(chars_root, "ryu_e2e")
        os.makedirs(char_dir, exist_ok=True)

        # Build a fighter whose SFF embedded palette is a corrupted cyan ramp,
        # while Classic1P.act stores authentic 1P colors in official Elecbyte reverse order (dest = 255 - i)
        # AND stores a flashy neon yellow ramp at raw .act bytes 0..47 (slots 255..240) that an un-reversed
        # reader would mistakenly apply to body indices 1..5!
        spr = Image.new("P", (16, 24), 0)
        corrupted_sff_pal = [0, 255, 255] * 256
        corrupted_sff_pal[0:3] = [0, 0, 0]
        spr.putpalette(corrupted_sff_pal)
        for y in range(4, 22):
            for x in range(4, 12):
                spr.putpixel((x, y), 1)  # Navy gi
        for x in range(5, 11):
            spr.putpixel((x, 4), 2)      # Red headband
            spr.putpixel((x, 6), 3)      # Skin face
            spr.putpixel((x, 7), 3)
            spr.putpixel((x, 21), 4)     # Dark boots/outline
            spr.putpixel((x, 12), 5)     # White belt
        pcx_buf = io.BytesIO()
        spr.save(pcx_buf, format="PCX")
        pcx_bytes = pcx_buf.getvalue()

        # Disembodied FX sprite (index 250) and 320x240 super cut-in sprite
        fx_spr = Image.new("P", (16, 16), 0)
        fx_spr.putpalette(corrupted_sff_pal)
        for xy in range(2, 14):
            fx_spr.putpixel((xy, xy), 250)
        fx_buf = io.BytesIO()
        fx_spr.save(fx_buf, format="PCX")
        fx_pcx = fx_buf.getvalue()

        cutin_spr = Image.new("P", (320, 240), 0)
        cutin_spr.putpalette(corrupted_sff_pal)
        for y in range(20, 220):
            for x in range(20, 300):
                cutin_spr.putpixel((x, y), 250)
        cutin_buf = io.BytesIO()
        cutin_spr.save(cutin_buf, format="PCX")
        cutin_pcx = cutin_buf.getvalue()

        def pack_sff(entries: list[tuple[int, int, int, int, int, int, bytes]]) -> bytes:
            hdr = bytearray(512)
            hdr[0:12] = b"ElecbyteSpr\x00"
            struct.pack_into("<I", hdr, 20, len(entries))
            struct.pack_into("<I", hdr, 24, 512)
            out = bytearray(hdr)
            for idx_e, (x_ax, y_ax, grp, img_n, prev_i, same_pal, raw_pcx) in enumerate(entries):
                cur_off = len(out)
                next_off = cur_off + 32 + len(raw_pcx) if idx_e + 1 < len(entries) else 0
                sub = struct.pack("<IIhhHHHxB", next_off, len(raw_pcx), x_ax, y_ax, grp, img_n, prev_i, same_pal) + b"\x00" * 12
                out.extend(sub)
                out.extend(raw_pcx)
            return bytes(out)

        write_bytes(
            os.path.join(char_dir, "ryu_e2e.sff"),
            pack_sff([
                (8, 24, 0, 0, 0, 0, pcx_bytes),
                (8, 16, 1000, 0, 0, 0, fx_pcx),
                (160, 120, 3000, 0, 0, 0, cutin_pcx),
            ]),
        )

        # Build reversed MUGEN .act (entry i -> palette index 255 - i)
        act_1p = bytearray(768)
        for fx_slot in range(240, 256):
            raw_i = 255 - fx_slot
            act_1p[raw_i * 3 : raw_i * 3 + 3] = bytes((255, 255, 0))
        authentic_map = {
            1: (32, 64, 200),    # Navy gi
            2: (220, 32, 32),    # Red headband
            3: (232, 184, 144),  # Natural skin
            4: (28, 24, 32),     # Dark outline
            5: (240, 240, 240),  # White belt
        }
        for pal_idx, rgb in authentic_map.items():
            raw_i = 255 - pal_idx
            act_1p[raw_i * 3 : raw_i * 3 + 3] = bytes(rgb)
        write_bytes(os.path.join(char_dir, "Classic1P.act"), bytes(act_1p))

        # Monochrome neon wash on pal1 so pal4 (pal.defaults = 4,1) must beat it cleanly
        act_neon = bytearray(768)
        for pal_idx in range(1, 16):
            raw_i = 255 - pal_idx
            act_neon[raw_i * 3 : raw_i * 3 + 3] = bytes((255, 10, 20))
        write_bytes(os.path.join(char_dir, "Neon2P.act"), bytes(act_neon))

        write_text(
            os.path.join(char_dir, "ryu_e2e.air"),
            "[Begin Action 0]\n0,0, 0,0, 6\n\n"
            "[Begin Action 20]\n0,0, 0,0, 6\n\n"
            "[Begin Action 200]\n0,0, 0,0, 5\n\n"
            "[Begin Action 1000]\n1000,0, 0,0, 4, , A\n\n"
            "[Begin Action 1010]\n0,0, 0,0, 5\n\n"
            "[Begin Action 3000]\n3000,0, 0,0, 4\n0,0, 0,0, 6\n",
        )
        write_text(
            os.path.join(char_dir, "ryu_e2e.def"),
            "[Info]\nname = \"Ryu E2E\"\ndisplayname = \"Ryu\"\npal.defaults = 4,1\n"
            "[Files]\nsprite = ryu_e2e.sff\nanim = ryu_e2e.air\npal1 = Neon2P.act\npal4 = Classic1P.act\n",
        )

        # Second character testing SFFv1 shared initial_palette (Sprite #0 = 9000,0; Sprite #1 = 0,0 same_pal=1 stripped trailer; Sprite #2 = 0,1 linked prev=1)
        chain_dir = os.path.join(chars_root, "sff_chain_e2e")
        os.makedirs(chain_dir, exist_ok=True)
        good_spr = Image.new("P", (16, 24), 0)
        good_pal = [0, 0, 0] * 256
        for pal_idx, rgb in authentic_map.items():
            good_pal[pal_idx * 3 : pal_idx * 3 + 3] = list(rgb)
        good_spr.putpalette(good_pal)
        for y in range(4, 22):
            for x in range(4, 12):
                good_spr.putpixel((x, y), 1)
        for x in range(5, 11):
            good_spr.putpixel((x, 4), 2)
            good_spr.putpixel((x, 6), 3)
            good_spr.putpixel((x, 21), 4)
            good_spr.putpixel((x, 12), 5)
        good_buf = io.BytesIO()
        good_spr.save(good_buf, format="PCX")
        good_pcx = good_buf.getvalue()
        stripped_pcx = good_pcx[:-769]  # Strip 0x0C + 768-byte trailer just like shared-palette SFFv1 sprites

        write_bytes(
            os.path.join(chain_dir, "sff_chain.sff"),
            pack_sff([
                (8, 24, 9000, 0, 0, 0, good_pcx),
                (8, 24, 0, 0, 0, 1, stripped_pcx),
                (8, 24, 0, 1, 1, 1, b""),
            ]),
        )
        write_text(
            os.path.join(chain_dir, "sff_chain.air"),
            "[Begin Action 0]\n0,0, 0,0, 6\n0,1, 0,0, 6\n\n[Begin Action 20]\n0,1, 0,0, 6\n\n[Begin Action 200]\n0,0, 0,0, 5\n",
        )
        write_text(
            os.path.join(chain_dir, "sff_chain.def"),
            "[Info]\nname = \"Chain E2E\"\n[Files]\nsprite = sff_chain.sff\nanim = sff_chain.air\n",
        )

        out_fgt_dir = os.path.join(self.work_dir, "fighters_32")
        mugen_py = os.path.join(self.tools_dir, "mugen_extractor", "mugen_extractor.py")
        r_mugen = subprocess.run(
            [sys.executable, mugen_py, "--src", chars_root, "--dest", out_fgt_dir, "--scale", "1.0", "--workers", "1"],
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(r_mugen.returncode, 0, f"mugen_extractor.py failed:\n{r_mugen.stdout}\n{r_mugen.stderr}")
        self.assertTrue(os.path.isfile(os.path.join(out_fgt_dir, "index.txt")))
        idx_lines = sorted(read_text(os.path.join(out_fgt_dir, "index.txt")).strip().splitlines())
        self.assertEqual(len(idx_lines), 2, f"Expected both characters extracted, got: {idx_lines}")

        def unpack_fgt_colors(fgt_file: str) -> tuple[int, int, int, set[tuple[int, int, int]]]:
            raw = read_bytes(fgt_file)
            self.assertEqual(raw[:4], b"FGT\x01")
            w_f, h_f, nf_f, _ = struct.unpack("<HHHH", raw[4:12])
            px_off = 12 + nf_f * 2
            rgbs: set[tuple[int, int, int]] = set()
            for pos in range(px_off, len(raw) - 1, 2):
                c565 = struct.unpack_from("<H", raw, pos)[0]
                if c565 != 0:
                    r8 = ((c565 >> 11) & 0x1F) * 255 // 31
                    g8 = ((c565 >> 5) & 0x3F) * 255 // 63
                    b8 = (c565 & 0x1F) * 255 // 31
                    rgbs.add((r8, g8, b8))
            return w_f, h_f, nf_f, rgbs

        w_r, h_r, _nf_r, ryu_cols = unpack_fgt_colors(os.path.join(out_fgt_dir, "ryu_e2e", "stand.fgt"))
        self.assertLessEqual(w_r, 64, "320x240 super cut-in must not inflate character canvas")
        self.assertLessEqual(h_r, 64, "320x240 super cut-in must not inflate character canvas")
        self.assertTrue(any(b > 160 and r < 60 for r, g, b in ryu_cols), f"Expected navy 1P gi from reversed .act, got {ryu_cols}")
        self.assertFalse(any(r > 230 and g > 230 and b < 30 for r, g, b in ryu_cols), f"Un-reversed .act yellow FX ramp leaked into body: {ryu_cols}")
        self.assertFalse(any(r < 20 and g > 230 and b > 230 for r, g, b in ryu_cols), f"Corrupted SFF cyan leaked into body: {ryu_cols}")

        _ws, _hs, _nfs, sp_cols = unpack_fgt_colors(os.path.join(out_fgt_dir, "ryu_e2e", "special1.fgt"))
        self.assertTrue(any(b > 160 and r < 60 for r, g, b in sp_cols), "Disembodied blend=A Action 1000 should be skipped in favor of body Action 1010")

        _wc, _hc, nfc, chain_cols = unpack_fgt_colors(os.path.join(out_fgt_dir, "sff_chain_e2e", "stand.fgt"))
        self.assertEqual(nfc, 2, "Linked prev sprite (0,1) should decode cleanly alongside (0,0)")
        self.assertTrue(any(b > 160 and r < 60 for r, g, b in chain_cols), f"SFFv1 same_pal=1 should inherit Sprite #0 initial_palette: {chain_cols}")


    # ------------------------------------------------------------------
    # 9. Recalbox MQTT Wheel, Scoring & Achievement Simulator (`simulate_recalbox_sync.py`)
    # ------------------------------------------------------------------
    def test_09_simulate_recalbox_sync_interactive_100ms_cps_sequence(self) -> None:
        sim_py = os.path.join(self.tools_dir, "recalbox_daemon", "simulate_recalbox_sync.py")
        self.assertTrue(os.path.isfile(sim_py), f"Missing packaged simulator: {sim_py}")

        # 9A. Interactive stdin prompt + `/api/mqtt/broker-target` HTTP discovery + 100 ms wheel + scoring/achievements
        self.mqtt.clear()
        http_reqs_before = self.http.requests
        r_sim = subprocess.run(
            [
                sys.executable,
                sim_py,
                "--http-port",
                str(self.http.port),
                "--cards-wait-s",
                "0.04",
                "--celebration-wait-s",
                "0.04",
            ],
            input="127.0.0.1\n",
            capture_output=True,
            text=True,
            timeout=15,
        )
        self.assertEqual(r_sim.returncode, 0, f"simulate_recalbox_sync.py failed:\n{r_sim.stdout}\n{r_sim.stderr}")
        self.assertIn("IP du broker MQTT ou du panneau ArcadeMatrix : ", r_sim.stdout)
        self.assertIn("[01/18]", r_sim.stdout)
        self.assertIn("[18/18]", r_sim.stdout)
        self.assertIn("PUBACK", r_sim.stdout)
        self.assertGreater(self.http.requests, http_reqs_before, "Expected /api/mqtt/broker-target HTTP probe")
        self.assertEqual(self.mqtt.connect_count, 1, "Simulator must use a single persistent MQTT TCP session")

        captured = self.mqtt.snapshot_with_times()
        self.assertEqual(len(captured), 18, f"Expected 18 MQTT QoS 1 PUBLISH messages, got {len(captured)}")

        expected_systems = ["cps3", "cps2", "cps1"]
        for i, exp_sys in enumerate(expected_systems):
            topic, payload, _ts = captured[i]
            self.assertEqual(topic, "system/playing/recalbox")
            self.assertEqual(
                payload,
                {"status": "browsing", "system": exp_sys, "type": "system"},
                f"Step {i + 1} system payload mismatch",
            )

        expected_games = [
            ("sf2", "Street Fighter II: The World Warrior"),
            ("sf2ce", "Street Fighter II': Champion Edition"),
            ("ffight", "Final Fight"),
            ("ghouls", "Ghouls'n Ghosts"),
            ("strider", "Strider"),
            ("captcomm", "Captain Commando"),
            ("knights", "Knights of the Round"),
            ("dino", "Cadillacs and Dinosaurs"),
            ("punisher", "The Punisher"),
            ("1941", "1941: Counter Attack"),
        ]
        for offset, (exp_rom, exp_title) in enumerate(expected_games, start=3):
            topic, payload, _ts = captured[offset]
            self.assertEqual(topic, "system/playing/recalbox")
            self.assertEqual(
                payload,
                {
                    "status": "browsing",
                    "system": "cps1",
                    "game": exp_rom,
                    "title": exp_title,
                    "rom_path": f"/recalbox/share/roms/cps1/{exp_rom}.zip",
                },
                f"Step {offset + 1} game payload mismatch",
            )

        # Post-wheel gameplay, Hall of Fame / RetroAchievements cards & celebrations (steps 14..18)
        self.assertEqual(captured[13][1]["status"], "playing")
        self.assertEqual(captured[13][1]["game"], "1941")

        self.assertEqual(captured[14][1]["status"], "sync_meta")
        self.assertEqual(captured[14][1]["game"], "1941")
        self.assertEqual(captured[14][1]["hiscores"][0], {"rank": 1, "tag": "RED", "score": "1,250,400"})
        self.assertEqual(captured[14][1]["ra"]["unlocked"], 18)
        self.assertEqual(captured[14][1]["ra"]["total"], 32)

        self.assertEqual(
            captured[15][1],
            {
                "status": "celebrate",
                "kind": "achievement",
                "system": "cps1",
                "game": "1941",
                "title": "Super Ace Clear",
                "points": 50,
                "hardcore": True,
            },
        )
        self.assertEqual(captured[16][1], {"status": "stopped"})
        self.assertEqual(
            captured[17][1],
            {
                "status": "celebrate",
                "kind": "highscore",
                "system": "cps1",
                "game": "1941",
                "title": "1941: Counter Attack",
                "rank": 1,
                "tag": "RED",
                "score": "1,890,500",
            },
        )

        wheel_timestamps = [ts for _t, _p, ts in captured[:13]]
        total_span = wheel_timestamps[-1] - wheel_timestamps[0]
        self.assertGreaterEqual(
            total_span,
            1.05,
            f"12 wheel intervals at 100 ms must span >= 1.05 s (~1.20 s nominal), got {total_span:.3f} s",
        )
        for idx in range(1, len(wheel_timestamps)):
            dt = wheel_timestamps[idx] - wheel_timestamps[idx - 1]
            self.assertGreaterEqual(
                dt,
                0.035,
                f"Packet coalescing detected between hop {idx} and {idx + 1} (dt={dt * 1000:.1f} ms)",
            )

        # 9B. Direct `<ip>:<port>` fallback + `--no-gameplay` wheel-only mode
        self.mqtt.clear()
        http_reqs_before_direct = self.http.requests
        r_direct = subprocess.run(
            [sys.executable, sim_py, "--delay-ms", "5", "--no-gameplay"],
            input=f"127.0.0.1:{self.mqtt.port}\n",
            capture_output=True,
            text=True,
            timeout=10,
        )
        self.assertEqual(
            r_direct.returncode, 0, f"Direct fallback run failed:\n{r_direct.stdout}\n{r_direct.stderr}"
        )
        self.assertEqual(
            self.http.requests,
            http_reqs_before_direct,
            "Explicit <ip>:<port> target must connect directly without HTTP probe",
        )
        self.assertEqual(self.mqtt.connect_count, 1)
        self.assertEqual(len(self.mqtt.snapshot()), 13)

    # ------------------------------------------------------------------
    # 10. MiSTer FPGA Full E2E (`install.sh` Auto-Detect + Explicit `5`,
    #     `MiSTer.ini` / `user-startup.sh` Patch, Live OSD / `.nvm` / `.mgl` / SAM)
    # ------------------------------------------------------------------
    def test_10_mister_fpga_install_sh_ps1_and_live_osd_nvm_mgl_sam_e2e(self) -> None:
        install_sh = os.path.join(self.tools_dir, "recalbox_daemon", "install.sh")
        install_ps1 = os.path.join(self.tools_dir, "recalbox_daemon", "install.ps1")

        # --- 10A. Verify `install.ps1` MiSTer FPGA structural & payload parity even on hosts without `pwsh` ---
        ps1_text = read_text(install_ps1)
        for token in (
            "5) MiSTer FPGA",
            '"5" { "mister" }',
            "/media/fat/MiSTer",
            "/media/fat/Scripts/.arcadematrix",
            "AM_B64_MISTER_DAEMON",
            "AM_B64_MISTER_COMP",
            "AM_B64_MISTER_LAUNCH",
            "--setup-mister",
            "/tmp/arcadematrix_daemon.log",
            "system/playing/mister",
        ):
            self.assertIn(token, ps1_text, f"Missing MiSTer FPGA token in install.ps1: {token}")

        # --- 10B. Auto-Detect (`1`) on a fresh MiSTer without `MiSTer.ini` (creates minimal `[MiSTer]`) ---
        m_auto_root = os.path.join(self.work_dir, "mister_auto_sh")
        os.makedirs(os.path.join(m_auto_root, "media", "fat", "_Arcade"), exist_ok=True)
        write_text(os.path.join(m_auto_root, "media", "fat", "MiSTer"), "ELF_MISTER_STUB")
        m_auto_bin = os.path.join(self.work_dir, "bin_mister_auto_sh")
        m_auto_env = create_mock_ssh_bin(
            m_auto_bin, m_auto_root, rewrite_stdin_and_b64=True, http_port=self.http.port
        )

        try:
            self.mqtt.clear()
            r_auto = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.15\n1\n127.0.0.1\n1\n\n\n",
                capture_output=True,
                text=True,
                env=m_auto_env,
                timeout=25,
            )
            self.assertEqual(r_auto.returncode, 0, f"install.sh MiSTer Auto-Detect failed:\n{r_auto.stdout}\n{r_auto.stderr}")
            self.assertIn("Console identified as: mister (User: root)", r_auto.stdout)
            self.assertIn("MiSTer Daemon PID", r_auto.stdout)

            created_ini = read_text(os.path.join(m_auto_root, "media", "fat", "MiSTer.ini"))
            self.assertEqual(created_ini, "[MiSTer]\nlog_file_entry=1\n")
            self.assertFalse(os.path.exists(os.path.join(m_auto_root, "media", "fat", "MiSTer.ini.bak.am")))

            osd_sh = os.path.join(m_auto_root, "media", "fat", "Scripts", "arcadematrix_sync.sh")
            self.assertTrue(os.access(osd_sh, os.X_OK))
            r_status = subprocess.run(["/bin/sh", osd_sh, "status"], capture_output=True, text=True, env=m_auto_env, timeout=10)
            self.assertEqual(r_status.returncode, 0, f"arcadematrix_sync.sh status failed:\n{r_status.stdout}\n{r_status.stderr}")
            self.assertIn("RUNNING", r_status.stdout)
        finally:
            stop_sandbox_daemons(m_auto_root)

        # --- 10C. Explicit `5) MiSTer FPGA` + Existing `MiSTer.ini` / `MiSTer_alt_1.ini` / `user-startup.sh`
        #          + Soft `menu.rbf` Reload + Full Live OSD / `.nvm` / `.mgl` / SAM MQTT Timeline ---
        m_root = os.path.join(self.work_dir, "mister_full_sh")
        fat_dir = os.path.join(m_root, "media", "fat")
        tmp_dir = os.path.join(m_root, "tmp")
        os.makedirs(os.path.join(fat_dir, "_Arcade"), exist_ok=True)
        os.makedirs(os.path.join(fat_dir, "_Favorites"), exist_ok=True)
        os.makedirs(os.path.join(fat_dir, "games", "SNES"), exist_ok=True)
        os.makedirs(os.path.join(fat_dir, "config", "nvram"), exist_ok=True)
        os.makedirs(os.path.join(fat_dir, "linux"), exist_ok=True)
        os.makedirs(tmp_dir, exist_ok=True)

        write_text(os.path.join(fat_dir, "MiSTer"), "ELF_MISTER_STUB")
        write_text(os.path.join(fat_dir, "menu.rbf"), "MENU_RBF_STUB")
        orig_ini = (
            "; User custom MiSTer config\n"
            "[MiSTer]\n"
            "vga_scaler=1\n"
            "log_file_entry=0 ; enable tmp hooks\n"
            "\n"
            "[SNES]\n"
            "video_mode=8\n"
        )
        write_text(os.path.join(fat_dir, "MiSTer.ini"), orig_ini)
        write_text(os.path.join(fat_dir, "MiSTer_alt_1.ini"), "[MiSTer]\nhdmi_audio_96k=1\n")
        write_text(
            os.path.join(fat_dir, "linux", "user-startup.sh"),
            "#!/bin/sh\n"
            "/media/fat/tty2oled/S60tty2oled start\n"
            "/media/fat/Scripts/zaparoo.sh -service start &\n",
        )

        write_text(os.path.join(tmp_dir, "CORENAME"), "MENU")
        write_text(os.path.join(tmp_dir, "RBFNAME"), "MENU")
        write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "0")
        mock_cmd_file = os.path.join(tmp_dir, "mock_mister_cmd")
        write_text(mock_cmd_file, "")

        sf2_mra = os.path.join(fat_dir, "_Arcade", "Street Fighter II.mra")
        write_text(
            sf2_mra,
            "<misterromdescription>\n"
            "  <name>Street Fighter II: The World Warrior</name>\n"
            "  <setname>sf2</setname>\n"
            "  <rbf>jtcps1</rbf>\n"
            "</misterromdescription>\n",
        )
        c1941_mra = os.path.join(fat_dir, "_Arcade", "1941 Counter Attack.mra")
        write_text(
            c1941_mra,
            "<misterromdescription>\n"
            "  <name>1941: Counter Attack</name>\n"
            "  <setname>1941</setname>\n"
            "  <rbf>jtcps1</rbf>\n"
            "</misterromdescription>\n",
        )
        sf2_nvm = os.path.join(fat_dir, "config", "nvram", "Street Fighter II.nvm")
        write_bytes(sf2_nvm, make_sf2_hi_bytes(50000, "RYU"))

        smw_rom = os.path.join(fat_dir, "games", "SNES", "Super Mario World (USA).sfc")
        write_bytes(smw_rom, b"SFC_ROM_STUB")
        smw_mgl = os.path.join(fat_dir, "_Favorites", "Super Mario World.mgl")
        write_text(
            smw_mgl,
            "<mistergamedescription>\n"
            "  <rbf>_Console/SNES</rbf>\n"
            '  <file delay="1" type="f" index="0" path="games/SNES/Super Mario World (USA).sfc"/>\n'
            "</mistergamedescription>\n",
        )

        m_bin = os.path.join(self.work_dir, "bin_mister_full_sh")
        m_env = create_mock_ssh_bin(m_bin, m_root, rewrite_stdin_and_b64=True, http_port=self.http.port)
        m_env["AM_MISTER_CMD"] = mock_cmd_file

        try:
            self.mqtt.clear()
            r_ins = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.16\n1\n127.0.0.1\n5\n\n\n",
                capture_output=True,
                text=True,
                env=m_env,
                timeout=25,
            )
            self.assertEqual(r_ins.returncode, 0, f"install.sh MiSTer choice 5 failed:\n{r_ins.stdout}\n{r_ins.stderr}")
            self.assertIn("Console identified as: mister (User: root)", r_ins.stdout)
            self.assertIn("MiSTer Daemon PID", r_ins.stdout)

            # Verify surgical MiSTer.ini + MiSTer_alt_1.ini patching & backup preservation
            self.assertEqual(read_text(os.path.join(fat_dir, "MiSTer.ini.bak.am")), orig_ini)
            patched_ini = read_text(os.path.join(fat_dir, "MiSTer.ini"))
            self.assertIn("log_file_entry=1 ; enable tmp hooks", patched_ini)
            self.assertIn("vga_scaler=1", patched_ini)
            self.assertIn("[SNES]\nvideo_mode=8", patched_ini)
            patched_alt = read_text(os.path.join(fat_dir, "MiSTer_alt_1.ini"))
            self.assertIn("log_file_entry=1", patched_alt)
            self.assertIn("hdmi_audio_96k=1", patched_alt)

            # Verify soft reload of menu.rbf when idle on MENU
            self.assertIn("load_core ", read_text(mock_cmd_file))
            self.assertIn("menu.rbf", read_text(mock_cmd_file))

            # Verify third-party user-startup.sh preservation (`tty2oled` + `Zaparoo`)
            startup_txt = read_text(os.path.join(fat_dir, "linux", "user-startup.sh"))
            self.assertIn("S60tty2oled start", startup_txt)
            self.assertIn("zaparoo.sh -service start", startup_txt)
            self.assertEqual(startup_txt.count("# >>> ArcadeMatrix Sync >>>"), 1)

            # Wait for initial MENU `stopped` state
            self.assertIsNotNone(
                self.mqtt.wait_for(lambda t, p: t == "system/playing/mister" and p.get("status") == "stopped"),
                f"Expected initial MENU stopped state; got {self.mqtt.snapshot()}",
            )

            # 1. Hover `_Arcade` root category in OSD (`type="system"`)
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "1")
            write_text(os.path.join(tmp_dir, "FILESELECT"), "active")
            write_text(os.path.join(tmp_dir, "FULLPATH"), "")
            write_text(os.path.join(tmp_dir, "CURRENTPATH"), "_Arcade")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "browsing"
                    and p.get("system") == "arcade"
                    and p.get("type") == "system"
                ),
                f"Missing _Arcade folder browsing event; got {self.mqtt.snapshot()}",
            )

            # 2. Hover `.mra` in `_Arcade` -> extracts `<setname>="sf2"`, `<rbf>="jtcps1"` -> `system="cps1"`
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "FULLPATH"), "_Arcade")
            write_text(os.path.join(tmp_dir, "CURRENTPATH"), "Street Fighter II")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "browsing"
                    and p.get("system") == "cps1"
                    and p.get("game") == "sf2"
                    and p.get("title") == "Street Fighter II: The World Warrior"
                ),
                f"Missing .mra browsing event; got {self.mqtt.snapshot()}",
            )

            # 3. Launch `.mra` -> `status="playing"` + `sync_meta` Hall of Fame (`50,000` `RYU`)
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "0")
            write_text(os.path.join(tmp_dir, "FILESELECT"), "selected")
            write_text(os.path.join(tmp_dir, "FULLPATH"), "_Arcade/Street Fighter II.mra")
            write_text(os.path.join(tmp_dir, "STARTPATH"), "_Arcade/Street Fighter II.mra")
            write_text(os.path.join(tmp_dir, "RBFNAME"), "jtcps1")
            write_text(os.path.join(tmp_dir, "CORENAME"), "sf2")
            write_text(os.path.join(tmp_dir, "GAMEID"), "Serial: sf2")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "playing"
                    and p.get("system") == "cps1"
                    and p.get("game") == "sf2"
                    and p.get("title") == "Street Fighter II: The World Warrior"
                ),
                f"Missing .mra playing event; got {self.mqtt.snapshot()}",
            )
            meta_evt = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/mister"
                and p.get("status") == "sync_meta"
                and p.get("game") == "sf2"
            )
            self.assertIsNotNone(meta_evt, f"Missing MiSTer sync_meta from .nvm; got {self.mqtt.snapshot()}")
            self.assertEqual(meta_evt["hiscores"][0]["score"], "50,000")
            self.assertEqual(meta_evt["hiscores"][0]["tag"], "RYU")

            # 4. Open OSD file selector mid-game to hover `1941`, then CANCEL (`FILESELECT="cancelled"`) -> restores `playing` `sf2`!
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "1")
            write_text(os.path.join(tmp_dir, "FILESELECT"), "active")
            write_text(os.path.join(tmp_dir, "FULLPATH"), "_Arcade")
            write_text(os.path.join(tmp_dir, "CURRENTPATH"), "1941 Counter Attack")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "browsing"
                    and p.get("game") == "1941"
                ),
                f"Missing mid-game OSD browsing event; got {self.mqtt.snapshot()}",
            )

            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "FILESELECT"), "cancelled")
            write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "0")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "playing"
                    and p.get("game") == "sf2"
                ),
                f"Cancelled OSD did not restore active playing game; got {self.mqtt.snapshot()}",
            )

            # 5. Mid-game `.nvm` flush during OSD `MENU_SAVE_CHECK` -> live `celebrate: highscore`!
            self.mqtt.clear()
            time.sleep(0.05)
            write_bytes(sf2_nvm, make_sf2_hi_bytes(980000, "KEN"))
            live_cel = self.mqtt.wait_for(
                lambda t, p: t == "system/playing/mister"
                and p.get("status") == "celebrate"
                and p.get("kind") == "highscore"
                and p.get("game") == "sf2",
                timeout=4.0,
            )
            self.assertIsNotNone(live_cel, f"Missing live mid-game .nvm celebration; got {self.mqtt.snapshot()}")
            self.assertEqual(live_cel["score"], "980,000")
            self.assertEqual(live_cel["tag"], "KEN")
            self.assertEqual(live_cel["rank"], 1)

            # 6. Return to `CORENAME="MENU"` -> `stopped` and ZERO duplicate celebration!
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "OSD_VISIBLE"), "0")
            write_text(os.path.join(tmp_dir, "FILESELECT"), "")
            write_text(os.path.join(tmp_dir, "STARTPATH"), "")
            write_text(os.path.join(tmp_dir, "GAMEID"), "")
            write_text(os.path.join(tmp_dir, "RBFNAME"), "MENU")
            write_text(os.path.join(tmp_dir, "CORENAME"), "MENU")
            self.assertIsNotNone(
                self.mqtt.wait_for(lambda t, p: t == "system/playing/mister" and p.get("status") == "stopped"),
                f"Missing stopped event on return to MENU; got {self.mqtt.snapshot()}",
            )
            time.sleep(0.55)
            dup_cels = [
                p
                for t, p in self.mqtt.snapshot()
                if t == "system/playing/mister" and isinstance(p, dict) and p.get("status") == "celebrate"
            ]
            self.assertEqual(dup_cels, [], f"Duplicate celebration emitted on stop after live OSD flush: {dup_cels}")

            # 7. Launch console `.mgl` shortcut (`_Favorites/Super Mario World.mgl` -> `system="snes"`)
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, "FILESELECT"), "selected")
            write_text(os.path.join(tmp_dir, "FULLPATH"), "_Favorites/Super Mario World.mgl")
            write_text(os.path.join(tmp_dir, "STARTPATH"), "_Favorites/Super Mario World.mgl")
            write_text(os.path.join(tmp_dir, "RBFNAME"), "SNES")
            write_text(os.path.join(tmp_dir, "CORENAME"), "SNES")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "playing"
                    and p.get("system") == "snes"
                    and p.get("game") == "Super Mario World (USA)"
                    and p.get("title") == "Super Mario World"
                ),
                f"Missing console .mgl playing event; got {self.mqtt.snapshot()}",
            )

            # 8. `MiSTer_SAM` attract mode active -> downgraded to `status="browsing"` (0 Showcase video transcode!)
            self.mqtt.clear()
            write_text(os.path.join(tmp_dir, ".SAM_tmp"), "active\n")
            write_text(os.path.join(tmp_dir, "SAM_Game.txt"), "1941\n")
            write_text(os.path.join(tmp_dir, "STARTPATH"), "_Arcade/1941 Counter Attack.mra")
            write_text(os.path.join(tmp_dir, "RBFNAME"), "jtcps1")
            write_text(os.path.join(tmp_dir, "CORENAME"), "1941")
            self.assertIsNotNone(
                self.mqtt.wait_for(
                    lambda t, p: t == "system/playing/mister"
                    and p.get("status") == "browsing"
                    and p.get("system") == "cps1"
                    and p.get("game") == "1941"
                ),
                f"MiSTer_SAM did not downgrade attract demo to browsing; got {self.mqtt.snapshot()}",
            )
            sam_playing = [
                p
                for t, p in self.mqtt.snapshot()
                if t == "system/playing/mister" and isinstance(p, dict) and p.get("status") == "playing"
            ]
            self.assertEqual(sam_playing, [], f"MiSTer_SAM leaked a playing event: {sam_playing}")

            # 9. `Action 2` (Check Logs) fetches `/tmp/arcadematrix_daemon.log`
            r_log = subprocess.run(
                ["bash", install_sh],
                input="10.0.0.16\n2\n5\n\n\n",
                capture_output=True,
                text=True,
                env=m_env,
                timeout=15,
            )
            self.assertEqual(r_log.returncode, 0, f"install.sh MiSTer Action 2 failed:\n{r_log.stdout}\n{r_log.stderr}")
            self.assertIn("mode=MiSTer FPGA", r_log.stdout)
            self.assertIn("PUB ok", r_log.stdout)
        finally:
            stop_sandbox_daemons(m_root)


if __name__ == "__main__":
    print(f"🔧 Running ArcadeMatrix Companion Tools E2E Suite (pwsh={PWSH_BIN or 'SKIPPED'})...")
    unittest.main(verbosity=2)

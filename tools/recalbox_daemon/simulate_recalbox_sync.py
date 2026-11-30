#!/usr/bin/env python3
"""
tools/recalbox_daemon/simulate_recalbox_sync.py
Standalone zero-dependency Recalbox MQTT wheel-browsing simulator for ArcadeMatrix.

Replays a realistic 13-step EmulationStation navigation burst over a single persistent
MQTT v3.1.1 TCP socket with `TCP_NODELAY = 1` (disabling Nagle's 200 ms coalescing so
every 100 ms hop arrives as a distinct packet on `esp32dev` / `esp32s3` / RPi):
  - Step A (Systems): `cps3` -> `cps2` -> `cps1`
  - Step B (10 CPS1 classics inside `cps1`):
      `sf2`, `sf2ce`, `ffight`, `ghouls`, `strider`,
      `captcomm`, `knights`, `dino`, `punisher`, `1941`

Automatically probes `GET http://<ip>/api/mqtt/broker-target` (ports 80 / 8080, 0.4 s
timeout) and falls back transparently to `<ip>:1883`, so entering either the ArcadeMatrix
panel IP or a standalone MQTT broker IP works out of the box on Windows, macOS, and Linux.
"""

from __future__ import annotations

import argparse
import json
import os
import socket
import struct
import sys
import time
from typing import Dict, List, Optional, Tuple

DEFAULT_TOPIC = "system/playing/recalbox"
DEFAULT_MQTT_PORT = 1883
DEFAULT_DELAY_MS = 100
HTTP_DISCOVERY_TIMEOUT_S = 0.4

SYSTEM_STEPS: List[str] = ["cps3", "cps2", "cps1"]

CPS1_GAME_STEPS: List[Tuple[str, str]] = [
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


def build_simulation_sequence() -> List[Tuple[str, Dict[str, str]]]:
    """Return `(human_label, payload_dict)` for all 13 Recalbox navigation steps."""
    sequence: List[Tuple[str, Dict[str, str]]] = []
    for sys_id in SYSTEM_STEPS:
        sequence.append(
            (
                f"system:{sys_id}",
                {
                    "status": "browsing",
                    "system": sys_id,
                    "type": "system",
                },
            )
        )
    for rom, title in CPS1_GAME_STEPS:
        sequence.append(
            (
                f"cps1/{rom} ({title})",
                {
                    "status": "browsing",
                    "system": "cps1",
                    "game": rom,
                    "title": title,
                    "rom_path": f"/recalbox/share/roms/cps1/{rom}.zip",
                },
            )
        )
    return sequence


def parse_host_and_optional_port(raw_target: str, default_port: int) -> Tuple[str, int, bool]:
    """Parse `<host>` or `<host>:<port>` (IPv4 / hostname). Returns `(host, port, explicit_port)`."""
    cleaned = raw_target.strip()
    if cleaned.startswith("http://"):
        cleaned = cleaned[len("http://") :]
    elif cleaned.startswith("mqtt://"):
        cleaned = cleaned[len("mqtt://") :]
    cleaned = cleaned.split("/", 1)[0].strip()

    if ":" in cleaned and cleaned.count(":") == 1:
        host_part, port_part = cleaned.rsplit(":", 1)
        if port_part.isdigit():
            port_val = int(port_part)
            if 1 <= port_val <= 65535:
                return host_part.strip(), port_val, True
    return cleaned, default_port, False


def _http_probe_broker_target(
    host: str, http_port: int, timeout_s: float = HTTP_DISCOVERY_TIMEOUT_S
) -> Optional[Tuple[str, int]]:
    """Query `GET http://<host>:<http_port>/api/mqtt/broker-target` with bounded wall-clock timeout."""
    deadline = time.perf_counter() + timeout_s
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        rem = deadline - time.perf_counter()
        if rem <= 0:
            return None
        sock.settimeout(rem)
        sock.connect((host, http_port))

        req = (
            f"GET /api/mqtt/broker-target HTTP/1.1\r\n"
            f"Host: {host}\r\n"
            f"Connection: close\r\n\r\n"
        ).encode("ascii", errors="ignore")
        sock.sendall(req)

        buf = bytearray()
        header_end = -1
        content_len: Optional[int] = None
        while len(buf) < 8192:
            rem = deadline - time.perf_counter()
            if rem <= 0:
                break
            sock.settimeout(rem)
            chunk = sock.recv(1024)
            if not chunk:
                break
            buf.extend(chunk)
            if header_end < 0:
                idx = buf.find(b"\r\n\r\n")
                if idx >= 0:
                    header_end = idx + 4
                    hdr_text = buf[:idx].decode("iso-8859-1", errors="replace")
                    for line in hdr_text.splitlines()[1:]:
                        if line.lower().startswith("content-length:"):
                            try:
                                content_len = int(line.split(":", 1)[1].strip())
                            except ValueError:
                                content_len = None
            if header_end >= 0 and content_len is not None and len(buf) >= header_end + content_len:
                break

        if header_end < 0:
            return None
        status_line = buf[:header_end].splitlines()[0].decode("iso-8859-1", errors="replace")
        if " 200 " not in status_line and not status_line.endswith(" 200"):
            return None
        body = buf[header_end : header_end + content_len if content_len is not None else len(buf)]
        data = json.loads(body.decode("utf-8", errors="replace"))
        if not isinstance(data, dict):
            return None
        resolved_host = str(data.get("host") or "").strip() or host
        if resolved_host in ("0.0.0.0", "127.0.0.1", "localhost") and host not in ("127.0.0.1", "localhost"):
            resolved_host = host
        resolved_port = int(data.get("port") or DEFAULT_MQTT_PORT)
        if not (1 <= resolved_port <= 65535):
            resolved_port = DEFAULT_MQTT_PORT
        return resolved_host, resolved_port
    except (OSError, ValueError, TypeError):
        return None
    finally:
        try:
            sock.close()
        except OSError:
            pass


def resolve_mqtt_endpoint(
    raw_target: str,
    cli_port: int,
    cli_port_explicit: bool,
    http_ports: Tuple[int, ...] = (80, 8080),
) -> Tuple[str, int, str]:
    """Resolve active `(mqtt_host, mqtt_port, source_label)` via `/api/mqtt/broker-target` or direct fallback."""
    host, parsed_port, target_had_port = parse_host_and_optional_port(raw_target, cli_port)
    if not host:
        raise ValueError("Empty broker/panel IP address.")

    if target_had_port or cli_port_explicit:
        return host, parsed_port, "direct"

    for hp in http_ports:
        probed = _http_probe_broker_target(host, hp, timeout_s=HTTP_DISCOVERY_TIMEOUT_S)
        if probed is not None:
            return probed[0], probed[1], f"http://{host}:{hp}/api/mqtt/broker-target"

    return host, parsed_port, "fallback-1883"


def _encode_mqtt_remaining_length(length: int) -> bytes:
    out = bytearray()
    while True:
        encoded = length % 128
        length //= 128
        if length > 0:
            encoded |= 0x80
        out.append(encoded)
        if length == 0:
            break
    return bytes(out)


def _encode_mqtt_utf8(text: str) -> bytes:
    raw = text.encode("utf-8")
    return struct.pack(">H", len(raw)) + raw


def build_mqtt_connect_packet(
    client_id: str,
    keepalive_s: int = 60,
    username: str = "",
    password: str = "",
) -> bytes:
    flags = 0x02  # Clean Session
    payload = bytearray(_encode_mqtt_utf8(client_id))
    if username:
        flags |= 0x80
        payload.extend(_encode_mqtt_utf8(username))
        if password:
            flags |= 0x40
            payload.extend(_encode_mqtt_utf8(password))

    var_header = b"\x00\x04MQTT\x04" + struct.pack(">BH", flags, keepalive_s)
    body = var_header + bytes(payload)
    return b"\x10" + _encode_mqtt_remaining_length(len(body)) + body


def build_mqtt_publish_packet(topic: str, payload_json: str) -> bytes:
    topic_bytes = _encode_mqtt_utf8(topic)
    msg_bytes = payload_json.encode("utf-8")
    body = topic_bytes + msg_bytes
    return b"\x30" + _encode_mqtt_remaining_length(len(body)) + body


def _recv_exact(sock: socket.socket, count: int) -> bytes:
    buf = bytearray()
    while len(buf) < count:
        chunk = sock.recv(count - len(buf))
        if not chunk:
            raise ConnectionError("Broker closed TCP connection unexpectedly")
        buf.extend(chunk)
    return bytes(buf)


def open_mqtt_session(
    host: str,
    port: int,
    username: str = "",
    password: str = "",
    connect_timeout_s: float = 3.0,
) -> socket.socket:
    """Open persistent MQTT v3.1.1 TCP socket with `TCP_NODELAY = 1` and verify `CONNACK`."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        sock.settimeout(connect_timeout_s)
        sock.connect((host, port))

        client_id = f"am-recalbox-sim-{os.getpid() & 0xFFFF:04x}"
        sock.sendall(build_mqtt_connect_packet(client_id, username=username, password=password))

        connack = _recv_exact(sock, 4)
        if connack[0] != 0x20 or connack[1] != 0x02 or connack[3] != 0x00:
            raise ConnectionError(f"MQTT CONNACK rejected by {host}:{port} (rc={connack[3]})")
        return sock
    except Exception:
        try:
            sock.close()
        except OSError:
            pass
        raise


def run_simulation(
    mqtt_host: str,
    mqtt_port: int,
    topic: str = DEFAULT_TOPIC,
    delay_ms: float = DEFAULT_DELAY_MS,
    loops: int = 1,
    username: str = "",
    password: str = "",
) -> int:
    sequence = build_simulation_sequence()
    total_per_loop = len(sequence)
    total_steps = total_per_loop * max(1, loops)
    delay_s = max(0.0, delay_ms / 1000.0)

    sock = open_mqtt_session(mqtt_host, mqtt_port, username=username, password=password)
    try:
        step_counter = 0
        start_t = time.perf_counter()
        for loop_idx in range(max(1, loops)):
            for idx, (label, payload_dict) in enumerate(sequence, start=1):
                if step_counter > 0 and delay_s > 0.0:
                    target_t = start_t + (step_counter * delay_s)
                    while True:
                        rem = target_t - time.perf_counter()
                        if rem <= 0.0:
                            break
                        time.sleep(min(rem, 0.02))

                payload_str = json.dumps(payload_dict, ensure_ascii=False, separators=(", ", ": "))
                pkt = build_mqtt_publish_packet(topic, payload_str)
                sock.sendall(pkt)
                step_counter += 1

                loop_prefix = f"[Loop {loop_idx + 1}/{loops}] " if loops > 1 else ""
                print(
                    f"{loop_prefix}[{idx:02d}/{total_per_loop:02d}] {topic} -> {label} | {payload_str}",
                    flush=True,
                )

        # Brief drain before clean MQTT DISCONNECT so the final marquee remains displayed on screen
        time.sleep(0.02)
        sock.sendall(b"\xe0\x00")
    finally:
        try:
            sock.close()
        except OSError:
            pass

    return total_steps


def main(argv: Optional[List[str]] = None) -> int:
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    cli_port_explicit = any(a == "--port" or a.startswith("--port=") for a in raw_argv)

    parser = argparse.ArgumentParser(
        description="Simulate a 100 ms Recalbox EmulationStation MQTT wheel run (cps3 -> cps2 -> cps1 -> 10 CPS1 games)."
    )
    parser.add_argument("--broker", default="", help="MQTT broker or ArcadeMatrix panel IP (prompted if omitted)")
    parser.add_argument("--port", type=int, default=DEFAULT_MQTT_PORT, help="Fallback MQTT TCP port (default: 1883)")
    parser.add_argument("--http-port", type=int, default=0, help="Optional explicit HTTP port for /api/mqtt/broker-target")
    parser.add_argument("--topic", default=DEFAULT_TOPIC, help=f"MQTT topic (default: {DEFAULT_TOPIC})")
    parser.add_argument("--delay-ms", type=float, default=float(DEFAULT_DELAY_MS), help="Delay between hops in ms (default: 100)")
    parser.add_argument("--loops", type=int, default=1, help="Number of full 13-step passes to run (default: 1)")
    parser.add_argument("--user", default="", help="Optional MQTT username")
    parser.add_argument("--password", default="", help="Optional MQTT password")
    args = parser.parse_args(raw_argv)

    target_input = args.broker.strip()
    if not target_input:
        try:
            target_input = input("IP du broker MQTT ou du panneau ArcadeMatrix : ").strip()
        except EOFError:
            target_input = ""

    if not target_input:
        print("Erreur : aucune adresse IP fournie.", file=sys.stderr)
        return 1

    http_ports = (args.http_port,) if args.http_port > 0 else (80, 8080)
    try:
        mqtt_host, mqtt_port, source = resolve_mqtt_endpoint(
            raw_target=target_input,
            cli_port=args.port,
            cli_port_explicit=cli_port_explicit,
            http_ports=http_ports,
        )
    except ValueError as exc:
        print(f"Erreur : {exc}", file=sys.stderr)
        return 1

    print(
        f"Connexion MQTT persistante (TCP_NODELAY=1) vers {mqtt_host}:{mqtt_port} "
        f"(résolution : {source}, intervalle : {args.delay_ms:.0f} ms)...",
        flush=True,
    )

    try:
        sent = run_simulation(
            mqtt_host=mqtt_host,
            mqtt_port=mqtt_port,
            topic=args.topic,
            delay_ms=args.delay_ms,
            loops=max(1, args.loops),
            username=args.user,
            password=args.password,
        )
    except Exception as exc:
        print(f"Erreur MQTT ({mqtt_host}:{mqtt_port}) : {exc}", file=sys.stderr)
        return 1

    print(f"Simulation terminée ({sent} événements publiés, dernier marquee maintenu à l'écran).", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

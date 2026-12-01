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
from typing import Any, Dict, List, Optional, Tuple

DEFAULT_TOPIC = "system/playing/recalbox"
DEFAULT_MQTT_PORT = 1883
DEFAULT_DELAY_MS = 100
DEFAULT_CARDS_WAIT_S = 16.0
DEFAULT_CELEBRATION_WAIT_S = 8.0
HTTP_DISCOVERY_TIMEOUT_S = 0.65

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


def build_simulation_sequence(full_stress: bool = False) -> List[Tuple[str, Dict[str, Any]]]:
    """Return `(human_label, payload_dict)` for Recalbox wheel navigation steps."""
    sequence: List[Tuple[str, Dict[str, Any]]] = []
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
    if full_stress:
        stress_steps: List[Tuple[str, Dict[str, Any]]] = [
            ("system:snes", {"status": "browsing", "system": "snes", "type": "system"}),
            (
                "snes/Chrono Trigger (France)",
                {
                    "status": "browsing",
                    "system": "snes",
                    "game": "Chrono Trigger (France)",
                    "title": "Chrono Trigger",
                    "rom_path": "/recalbox/share/roms/snes/Chrono Trigger (France).sfc",
                },
            ),
            (
                "snes/The Addams Family (France)",
                {
                    "status": "browsing",
                    "system": "snes",
                    "game": "The Addams Family (France)",
                    "title": "The Addams Family",
                    "rom_path": "/recalbox/share/roms/snes/The Addams Family (France).sfc",
                },
            ),
            (
                "snes/Chrono Trigger (France) [revisit]",
                {
                    "status": "browsing",
                    "system": "snes",
                    "game": "Chrono Trigger (France)",
                    "title": "Chrono Trigger",
                    "rom_path": "/recalbox/share/roms/snes/Chrono Trigger (France).sfc",
                },
            ),
            ("system:mame", {"status": "browsing", "system": "mame", "type": "system"}),
            (
                "mame/zupapa (tail of 11,308-entry mame)",
                {
                    "status": "browsing",
                    "system": "mame",
                    "game": "zupapa",
                    "title": "Zupapa!",
                    "rom_path": "/recalbox/share/roms/mame/zupapa.zip",
                },
            ),
            (
                "mame/homebrew_missing_rom (miss test)",
                {
                    "status": "browsing",
                    "system": "mame",
                    "game": "homebrew_missing_rom",
                    "title": "Homebrew Missing ROM",
                    "rom_path": "/recalbox/share/roms/mame/homebrew_missing_rom.zip",
                },
            ),
            (
                "mame/zupapa [revisit after miss]",
                {
                    "status": "browsing",
                    "system": "mame",
                    "game": "zupapa",
                    "title": "Zupapa!",
                    "rom_path": "/recalbox/share/roms/mame/zupapa.zip",
                },
            ),
        ]
        sequence.extend(stress_steps)
    return sequence


def build_gameplay_sequence(
    cards_wait_s: float = DEFAULT_CARDS_WAIT_S,
    celebration_wait_s: float = DEFAULT_CELEBRATION_WAIT_S,
) -> List[Tuple[str, Dict[str, Any], float, str]]:
    """Return `(label, payload_dict, pre_delay_s, post_note)` for post-wheel launch, scoring & achievements."""
    launch_delay = min(0.35, max(0.01, cards_wait_s))
    meta_delay = min(0.15, max(0.01, cards_wait_s))
    stop_meta_delay = min(0.15, max(0.01, celebration_wait_s))
    return [
        (
            "launch:cps1/1941 (Playing)",
            {
                "status": "playing",
                "system": "cps1",
                "game": "1941",
                "title": "1941: Counter Attack",
                "rom_path": "/recalbox/share/roms/cps1/1941.zip",
            },
            launch_delay,
            "",
        ),
        (
            "sync_meta:cps1/1941 (Hall of Fame + RetroAchievements)",
            {
                "status": "sync_meta",
                "system": "cps1",
                "game": "1941",
                "title": "1941: Counter Attack",
                "hiscores": [
                    {"rank": 1, "tag": "RED", "score": "1,250,400"},
                    {"rank": 2, "tag": "ACE", "score": "980,200"},
                    {"rank": 3, "tag": "CAP", "score": "745,000"},
                ],
                "ra": {
                    "unlocked": 18,
                    "total": 32,
                    "points": 245,
                    "hardcore": True,
                    "recent_title": "Counter Attack Ace",
                },
            },
            meta_delay,
            (
                f"   -> Affichage DMD des cartes In-Game (Marquee 3.5s -> Hall of Fame -> RetroAchievements, "
                f"attente {cards_wait_s:.1f}s)..."
                if cards_wait_s >= 1.0
                else ""
            ),
        ),
        (
            "celebrate:achievement (Super Ace Clear - 50 pts HARDCORE)",
            {
                "status": "celebrate",
                "kind": "achievement",
                "system": "cps1",
                "game": "1941",
                "title": "Super Ace Clear",
                "points": 50,
                "hardcore": True,
            },
            max(0.0, cards_wait_s),
            (
                f"   -> Animation DMD Trophée RetroAchievements en cours (attente {celebration_wait_s:.1f}s)..."
                if celebration_wait_s >= 1.0
                else ""
            ),
        ),
        (
            "stopped:cps1/1941 (Retour EmulationStation)",
            {
                "status": "stopped",
            },
            max(0.0, celebration_wait_s),
            "",
        ),
        (
            "celebrate:highscore (#1 RED - 1,890,500 NEW RECORD!)",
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
            stop_meta_delay,
            "   -> Animation DMD Nouveau Record High-Score lancée sur le panneau !",
        ),
    ]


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


def _abort_close_socket(sock: Optional[socket.socket]) -> None:
    """Close failed/timed-out socket with `SO_LINGER={1,0}` (`RST`) so ESP32 LwIP frees the PCB immediately."""
    if sock is None:
        return
    try:
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    except OSError:
        pass
    try:
        sock.close()
    except OSError:
        pass


def _build_simulator_client_id() -> str:
    """Deterministic host-scoped MQTT ClientId matching `arcadematrix_daemon.py`.

    Ensures `EmbeddedMqttBroker::on_connected()` on ESP32 immediately evicts any half-open
    zombie socket left behind if a prior simulator run was interrupted (`Ctrl+C`) or hit Wi-Fi loss.
    """
    host_tag = ""
    try:
        raw_h = socket.gethostname()
        host_tag = "".join(ch for ch in raw_h if ch.isalnum())[:12]
    except OSError:
        pass
    return f"am_sim_{host_tag or 'host'}"[:23]


def _http_probe_broker_target(
    host: str, http_port: int, timeout_s: float = HTTP_DISCOVERY_TIMEOUT_S
) -> Optional[Tuple[str, int]]:
    """Query `GET http://<host>:<http_port>/api/mqtt/broker-target` with bounded wall-clock timeout."""
    deadline = time.perf_counter() + timeout_s
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    clean_eof = False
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
                clean_eof = True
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
                clean_eof = True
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
        if clean_eof:
            try:
                sock.close()
            except OSError:
                pass
        else:
            _abort_close_socket(sock)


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


def build_mqtt_publish_packet(topic: str, payload_json: str, packet_id: int = 1) -> bytes:
    """Build an MQTT v3.1.1 QoS 1 PUBLISH packet (`0x32`), matching `arcadematrix_daemon.py`."""
    topic_bytes = _encode_mqtt_utf8(topic)
    pkt_id_bytes = struct.pack(">H", packet_id & 0xFFFF)
    msg_bytes = payload_json.encode("utf-8")
    body = topic_bytes + pkt_id_bytes + msg_bytes
    return b"\x32" + _encode_mqtt_remaining_length(len(body)) + body


def _recv_exact(sock: socket.socket, count: int) -> bytes:
    buf = bytearray()
    while len(buf) < count:
        chunk = sock.recv(count - len(buf))
        if not chunk:
            raise ConnectionError("Broker closed TCP connection unexpectedly")
        buf.extend(chunk)
    return bytes(buf)


def _recv_mqtt_packet(sock: socket.socket, deadline: float) -> Tuple[int, int, bytes]:
    rem_time = deadline - time.perf_counter()
    if rem_time <= 0:
        raise TimeoutError("Timed out waiting for MQTT packet from broker")
    sock.settimeout(rem_time)
    hdr = _recv_exact(sock, 1)[0]

    mult = 1
    rem_len = 0
    for _ in range(4):
        rem_time = deadline - time.perf_counter()
        if rem_time <= 0:
            raise TimeoutError("Timed out reading MQTT remaining length")
        sock.settimeout(rem_time)
        enc = _recv_exact(sock, 1)[0]
        rem_len += (enc & 0x7F) * mult
        if (enc & 0x80) == 0:
            break
        mult *= 128
    else:
        raise ConnectionError("Malformed MQTT variable-length header")

    body = b""
    if rem_len > 0:
        rem_time = deadline - time.perf_counter()
        if rem_time <= 0:
            raise TimeoutError("Timed out reading MQTT packet body")
        sock.settimeout(rem_time)
        body = _recv_exact(sock, rem_len)
    return (hdr & 0xF0), (hdr & 0x0F), body


def await_mqtt_puback(sock: socket.socket, expected_packet_id: int, timeout_s: float = 3.0) -> None:
    """Wait for `PUBACK` (`0x40`) matching `expected_packet_id`, mirroring `arcadematrix_daemon.py`."""
    deadline = time.perf_counter() + timeout_s
    while True:
        pkt_type, _flags, body = _recv_mqtt_packet(sock, deadline)
        if pkt_type == 0xD0:  # Interleaved PINGRESP
            continue
        if pkt_type == 0x40 and len(body) == 2:
            ack_id = struct.unpack(">H", body)[0]
            if ack_id == (expected_packet_id & 0xFFFF):
                return
            raise ConnectionError(f"Unexpected MQTT PUBACK id {ack_id} (expected {expected_packet_id})")


def open_mqtt_session(
    host: str,
    port: int,
    username: str = "",
    password: str = "",
    connect_timeout_s: float = 3.0,
    max_attempts: int = 2,
) -> socket.socket:
    """Open persistent MQTT v3.1.1 TCP socket with `TCP_NODELAY = 1`, session takeover & 1-retry resilience."""
    client_id = _build_simulator_client_id()
    last_exc: Optional[Exception] = None
    for attempt in range(max(1, max_attempts)):
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            sock.settimeout(connect_timeout_s)
            sock.connect((host, port))
            sock.sendall(build_mqtt_connect_packet(client_id, username=username, password=password))

            connack = _recv_exact(sock, 4)
            if connack[0] != 0x20 or connack[1] != 0x02 or connack[3] != 0x00:
                raise ConnectionError(f"MQTT CONNACK rejected by {host}:{port} (rc={connack[3]})")
            return sock
        except Exception as exc:
            last_exc = exc
            _abort_close_socket(sock)
            if attempt + 1 < max_attempts:
                time.sleep(0.25)
    assert last_exc is not None
    raise last_exc


def _sleep_with_mqtt_keepalive(sock: socket.socket, duration_s: float) -> None:
    """Sleep `duration_s` while exchanging MQTT `PINGREQ`/`PINGRESP` every 5 s on long dwells."""
    if duration_s <= 0.0:
        return
    end_t = time.perf_counter() + duration_s
    next_ping_t = time.perf_counter() + 5.0
    while True:
        now_t = time.perf_counter()
        rem = end_t - now_t
        if rem <= 0.0:
            break
        if now_t >= next_ping_t and rem > 0.25:
            sock.sendall(b"\xc0\x00")
            pkt_type, _f, _b = _recv_mqtt_packet(sock, time.perf_counter() + 2.5)
            if pkt_type != 0xD0:
                raise ConnectionError(f"Expected MQTT PINGRESP (0xD0), got 0x{pkt_type:02X}")
            next_ping_t = time.perf_counter() + 5.0
            continue
        time.sleep(min(rem, 0.02 if rem < 0.2 else 0.1))


def run_simulation(
    mqtt_host: str,
    mqtt_port: int,
    topic: str = DEFAULT_TOPIC,
    delay_ms: float = DEFAULT_DELAY_MS,
    loops: int = 1,
    username: str = "",
    password: str = "",
    include_gameplay: bool = True,
    cards_wait_s: float = DEFAULT_CARDS_WAIT_S,
    celebration_wait_s: float = DEFAULT_CELEBRATION_WAIT_S,
    full_stress: bool = False,
) -> int:
    wheel_seq = build_simulation_sequence(full_stress=full_stress)
    gameplay_seq = (
        build_gameplay_sequence(cards_wait_s=cards_wait_s, celebration_wait_s=celebration_wait_s)
        if include_gameplay
        else []
    )
    total_per_loop = len(wheel_seq) + len(gameplay_seq)
    total_steps = total_per_loop * max(1, loops)
    delay_s = max(0.0, delay_ms / 1000.0)

    sock = open_mqtt_session(mqtt_host, mqtt_port, username=username, password=password)
    try:
        step_counter = 0
        pkt_id = 0
        for loop_idx in range(max(1, loops)):
            loop_prefix = f"[Loop {loop_idx + 1}/{loops}] " if loops > 1 else ""
            for idx, (label, payload_dict) in enumerate(wheel_seq, start=1):
                if step_counter > 0 and delay_s > 0.0:
                    _sleep_with_mqtt_keepalive(sock, delay_s)

                pkt_id = (pkt_id % 65535) + 1
                payload_str = json.dumps(payload_dict, ensure_ascii=False, separators=(", ", ": "))
                pkt = build_mqtt_publish_packet(topic, payload_str, packet_id=pkt_id)
                t_send = time.perf_counter()
                sock.sendall(pkt)
                await_mqtt_puback(sock, pkt_id, timeout_s=3.5)
                ack_ms = (time.perf_counter() - t_send) * 1000.0
                step_counter += 1

                print(
                    f"{loop_prefix}[{idx:02d}/{total_per_loop:02d}] {topic} -> {label} "
                    f"(PUBACK {ack_ms:.1f} ms) | {payload_str}",
                    flush=True,
                )

            for g_offset, (label, payload_dict, pre_delay_s, post_note) in enumerate(
                gameplay_seq, start=len(wheel_seq) + 1
            ):
                if pre_delay_s > 0.0:
                    _sleep_with_mqtt_keepalive(sock, pre_delay_s)

                pkt_id = (pkt_id % 65535) + 1
                payload_str = json.dumps(payload_dict, ensure_ascii=False, separators=(", ", ": "))
                pkt = build_mqtt_publish_packet(topic, payload_str, packet_id=pkt_id)
                t_send = time.perf_counter()
                sock.sendall(pkt)
                await_mqtt_puback(sock, pkt_id, timeout_s=3.5)
                ack_ms = (time.perf_counter() - t_send) * 1000.0
                step_counter += 1

                print(
                    f"{loop_prefix}[{g_offset:02d}/{total_per_loop:02d}] {topic} -> {label} "
                    f"(PUBACK {ack_ms:.1f} ms) | {payload_str}",
                    flush=True,
                )
                if post_note:
                    print(post_note, flush=True)

        # Allow the final celebration / marquee to settle on screen before clean MQTT DISCONNECT
        time.sleep(max(0.08, min(delay_s, 0.15)))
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
        description=(
            "Simulate a Recalbox EmulationStation MQTT wheel run "
            "(cps3 -> cps2 -> cps1 -> 10 CPS1 games -> Hall of Fame / RetroAchievements / Celebrations)."
        )
    )
    parser.add_argument("--broker", default="", help="MQTT broker or ArcadeMatrix panel IP (prompted if omitted)")
    parser.add_argument("--port", type=int, default=DEFAULT_MQTT_PORT, help="Fallback MQTT TCP port (default: 1883)")
    parser.add_argument("--http-port", type=int, default=0, help="Optional explicit HTTP port for /api/mqtt/broker-target")
    parser.add_argument("--topic", default=DEFAULT_TOPIC, help=f"MQTT topic (default: {DEFAULT_TOPIC})")
    parser.add_argument("--delay-ms", type=float, default=float(DEFAULT_DELAY_MS), help="Delay between wheel hops in ms (default: 100)")
    parser.add_argument("--loops", type=int, default=1, help="Number of full simulation passes to run (default: 1)")
    parser.add_argument("--no-gameplay", action="store_true", help="Run only the wheel navigation without scoring/achievements")
    parser.add_argument(
        "--full-stress",
        action="store_true",
        help="Append European SNES titles, 11,308-entry MAME tail/miss probes, and same-game revisits",
    )
    parser.add_argument("--cards-wait-s", type=float, default=DEFAULT_CARDS_WAIT_S, help=f"Dwell time in s for Hall of Fame + RetroAchievements cards (default: {DEFAULT_CARDS_WAIT_S})")
    parser.add_argument("--celebration-wait-s", type=float, default=DEFAULT_CELEBRATION_WAIT_S, help=f"Dwell time in s for Achievement celebration before High-Score record (default: {DEFAULT_CELEBRATION_WAIT_S})")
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
        f"Connexion MQTT QoS 1 persistante (TCP_NODELAY=1) vers {mqtt_host}:{mqtt_port} "
        f"(résolution : {source}, intervalle roue : {args.delay_ms:.0f} ms)...",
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
            include_gameplay=not args.no_gameplay,
            cards_wait_s=max(0.0, args.cards_wait_s),
            celebration_wait_s=max(0.0, args.celebration_wait_s),
            full_stress=args.full_stress,
        )
    except Exception as exc:
        print(f"Erreur MQTT ({mqtt_host}:{mqtt_port}) : {exc}", file=sys.stderr)
        return 1

    print(f"Simulation terminée ({sent} événements publiés avec succès).", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

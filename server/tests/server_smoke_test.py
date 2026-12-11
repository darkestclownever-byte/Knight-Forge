#!/usr/bin/env python3
"""Small localhost integration test for the C multiplayer service."""

from __future__ import annotations

import base64
import hashlib
import hmac
import http.client
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time
import urllib.parse

ROOT = Path(__file__).resolve().parents[2]
SERVER_BINARY = ROOT / "server" / "chess_server"


def request(port: int, method: str, path: str, fields=None, expected: int = 200) -> str:
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
    body = urllib.parse.urlencode(fields or {}) if fields is not None else None
    headers = (
        {"Content-Type": "application/x-www-form-urlencoded"}
        if fields is not None
        else {}
    )
    connection.request(method, path, body=body, headers=headers)
    response = connection.getresponse()
    payload = response.read().decode("utf-8")
    status = response.status
    connection.close()
    assert status == expected, f"{method} {path}: {status}: {payload}"
    return payload


def assert_account_and_puzzles(port: int) -> None:
    request(
        port, "POST", "/api/auth/firebase", {"id_token": "not-a-jwt"},
        expected=400,
    )
    request(
        port, "POST", "/api/auth/firebase",
        {"id_token": "a" * 60 + "." + "b" * 40 + "." + "c" * 40},
        expected=503,
    )
    request(
        port, "POST", "/api/auth/register",
        {"username": "g_" + "0" * 22, "password": "KnightForge!123"},
        expected=400,
    )
    registration = request(
        port, "POST", "/api/auth/register",
        {"username": "Smoke_User", "password": "KnightForge!123"},
    ).split("|")
    assert len(registration) == 3 and registration[0] == "ACCOUNT"
    account_token = registration[1]
    status = request(
        port, "POST", "/api/puzzles/status", {"account_token": account_token}
    ).split("|")
    assert status[0] == "PUZZLE_STATUS" and status[1:3] == ["0", "3"]

    catalog = {}
    with (ROOT / "server" / "data" / "puzzles.tsv").open(
        encoding="utf-8"
    ) as puzzle_file:
        for line in puzzle_file:
            if line.startswith("#"):
                continue
            puzzle_id, _rating, fen, solution = line.rstrip("\n").split("|")
            catalog[puzzle_id] = (fen, solution.split())

    for solved_count in range(1, 4):
        puzzle = request(
            port, "POST", "/api/puzzles/next", {"account_token": account_token}
        ).split("|")
        assert len(puzzle) == 6 and puzzle[0] == "PUZZLE"
        puzzle_id = puzzle[1]
        assert puzzle_id in catalog and puzzle[3] == catalog[puzzle_id][0]
        solution = catalog[puzzle_id][1]
        move_index = 0
        while True:
            result = request(
                port, "POST", "/api/puzzles/move",
                {"account_token": account_token, "puzzle": puzzle_id,
                 "move": solution[move_index]},
            ).split("|")
            assert result[0:2] == ["PUZZLE_MOVE", "CORRECT"]
            if result[2] == "-":
                assert result[3] == "1"
            else:
                assert result[2] == solution[move_index + 1]
                move_index += 2
            if result[3] == "1":
                assert int(result[4]) == solved_count
                break

    status = request(
        port, "POST", "/api/puzzles/status", {"account_token": account_token}
    ).split("|")
    assert status[1:3] == ["3", "3"]
    request(
        port, "POST", "/api/puzzles/next", {"account_token": account_token},
        expected=429,
    )

    login = request(
        port, "POST", "/api/auth/login",
        {"username": "SMOKE_USER", "password": "KnightForge!123"},
    ).split("|")
    assert login[0] == "ACCOUNT" and login[2] == "Smoke_User"
    request(
        port, "POST", "/api/auth/login",
        {"username": "Smoke_User", "password": "wrong-password"},
        expected=401,
    )
    request(
        port, "POST", "/api/auth/register",
        {"username": "smoke_user", "password": "KnightForge!123"},
        expected=409,
    )
    request(port, "POST", "/api/auth/logout", {"account_token": login[1]})
    request(
        port, "POST", "/api/puzzles/status", {"account_token": login[1]},
        expected=401,
    )

    second_account = request(
        port, "POST", "/api/auth/register",
        {"username": "Puzzle_User", "password": "KnightForge!456"},
    ).split("|")
    first = request(
        port, "POST", "/api/puzzles/next",
        {"account_token": second_account[1]},
    ).split("|")
    wrong = request(
        port, "POST", "/api/puzzles/move",
        {"account_token": second_account[1], "puzzle": first[1], "move": "a1a1"},
    ).split("|")
    assert wrong[0:2] == ["PUZZLE_MOVE", "WRONG"] and wrong[3:5] == ["0", "0"]
    resumed = request(
        port, "POST", "/api/puzzles/next",
        {"account_token": second_account[1]},
    ).split("|")
    assert resumed[1] == first[1]


def assert_voice_optional_without_relay() -> None:
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]

    temporary_database = tempfile.TemporaryDirectory(prefix="knightforge-optional-")
    environment = os.environ.copy()
    environment.pop("FIREBASE_WEB_API_KEY", None)
    for key in ("CHESS_STUN_URI", "CHESS_TURN_URIS", "CHESS_TURN_SECRET"):
        environment.pop(key, None)
    environment["CHESS_BIND"] = "127.0.0.1"
    environment["CHESS_PORT"] = str(port)
    environment["CHESS_DB_PATH"] = str(Path(temporary_database.name) / "server.sqlite3")
    environment["CHESS_PUZZLE_FILE"] = str(ROOT / "server" / "data" / "puzzles.tsv")
    process = subprocess.Popen(
        [str(SERVER_BINARY)], cwd=ROOT, env=environment,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + 5.0
        while True:
            if process.poll() is not None:
                raise RuntimeError("C server exited before becoming ready")
            try:
                assert request(port, "GET", "/health") == "OK"
                break
            except (OSError, http.client.HTTPException):
                if time.monotonic() >= deadline:
                    raise RuntimeError("C server did not become ready")
                time.sleep(0.05)
        white = request(port, "POST", "/api/create", {}).split("|")
        black = request(port, "POST", "/api/join", {"code": white[2]}).split("|")
        request(port, "POST", "/api/voice/config", {"token": white[1]}, expected=503)
        assert request(
            port, "POST", "/api/move",
            {"token": white[1], "from": 12, "to": 28,
             "promotion": 0, "seq": 2},
        ) == "OK|3"
        assert black[0] == "SESSION"
    finally:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)
        temporary_database.cleanup()


def main() -> None:
    assert_voice_optional_without_relay()
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]

    temporary_database = tempfile.TemporaryDirectory(prefix="knightforge-smoke-")
    environment = os.environ.copy()
    environment.pop("FIREBASE_WEB_API_KEY", None)
    environment["CHESS_BIND"] = "127.0.0.1"
    environment["CHESS_PORT"] = str(port)
    environment["CHESS_DB_PATH"] = str(Path(temporary_database.name) / "server.sqlite3")
    environment["CHESS_PUZZLE_FILE"] = str(ROOT / "server" / "data" / "puzzles.tsv")
    environment["CHESS_STUN_URI"] = "stun:127.0.0.1:3478"
    environment["CHESS_TURN_URIS"] = (
        "turn:127.0.0.1:3478?transport=udp,"
        "turn:127.0.0.1:3478?transport=tcp"
    )
    environment["CHESS_TURN_SECRET"] = "test-turn-secret-with-at-least-32-bytes"
    process = subprocess.Popen(
        [str(SERVER_BINARY)],
        cwd=ROOT,
        env=environment,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    try:
        deadline = time.monotonic() + 5.0
        while True:
            if process.poll() is not None:
                raise RuntimeError("C server exited before becoming ready")
            try:
                assert request(port, "GET", "/health") == "OK"
                break
            except (OSError, http.client.HTTPException):
                if time.monotonic() >= deadline:
                    raise RuntimeError("C server did not become ready")
                time.sleep(0.05)

        assert_account_and_puzzles(port)
        white = request(port, "POST", "/api/create", {}).split("|")
        assert white[0] == "SESSION" and white[3] == "1" and white[4] == "WAITING"
        waiting_state = request(
            port, "POST", "/api/state", {"token": white[1]}
        ).split("|")
        assert waiting_state[0] == "STATE" and waiting_state[2] == "WAITING"
        assert len(waiting_state[8]) == 64

        black = request(port, "POST", "/api/join", {"code": white[2]}).split("|")
        assert black[0] == "SESSION" and black[3] == "-1" and black[4] == "ACTIVE"

        voice_config = request(
            port, "POST", "/api/voice/config", {"token": white[1]}
        ).split("|")
        assert len(voice_config) == 5 and voice_config[0] == "VOICE_CONFIG"
        assert voice_config[1] == "stun:127.0.0.1:3478"
        assert voice_config[2].startswith("turn:127.0.0.1:3478")
        expected_credential = base64.b64encode(hmac.new(
            environment["CHESS_TURN_SECRET"].encode("utf-8"),
            voice_config[3].encode("utf-8"), hashlib.sha1,
        ).digest()).decode("ascii")
        assert voice_config[4] == expected_credential
        assert voice_config[3].endswith(f"{white[2]}-0")
        assert request(
            port, "POST", "/api/voice/config", {"token": black[1]}
        ).split("|")[3].endswith(f"{white[2]}-1")
        request(
            port, "POST", "/api/voice/config", {"token": "0" * 64},
            expected=401,
        )

        call_id = "a1" * 16
        offer_payload = base64.b64encode(
            b'{"type":"offer","sdp":"v=0"}'
        ).decode("ascii")
        assert request(
            port, "POST", "/api/voice/send",
            {"token": white[1], "call": call_id, "kind": "offer",
             "data": offer_payload},
        ) == "OK|1"
        assert request(
            port, "POST", "/api/voice/poll",
            {"token": white[1], "after": 0},
        ) == "EMPTY|1"
        incoming_offer = request(
            port, "POST", "/api/voice/poll",
            {"token": black[1], "after": 0},
        ).split("|")
        assert incoming_offer == ["VOICE", "1", "0", call_id,
                                  "offer", offer_payload]
        candidate_payload = base64.b64encode(
            b'{"mid":"0","line":0,"sdp":"candidate:1"}'
        ).decode("ascii")
        assert request(
            port, "POST", "/api/voice/send",
            {"token": black[1], "call": call_id, "kind": "candidate",
             "data": candidate_payload},
        ) == "OK|2"
        incoming_candidate = request(
            port, "POST", "/api/voice/poll",
            {"token": white[1], "after": 1},
        ).split("|")
        assert incoming_candidate == ["VOICE", "2", "1", call_id,
                                      "candidate", candidate_payload]
        request(
            port, "POST", "/api/voice/send",
            {"token": white[1], "call": "bad", "kind": "offer",
             "data": offer_payload}, expected=400,
        )

        request(
            port,
            "POST",
            "/api/move",
            {"token": black[1], "from": 52, "to": 36, "promotion": 0, "seq": 2},
            expected=403,
        )
        assert request(
            port,
            "POST",
            "/api/move",
            {"token": white[1], "from": 12, "to": 28, "promotion": 0, "seq": 2},
        ) == "OK|3"
        assert request(
            port,
            "POST",
            "/api/move",
            {"token": black[1], "from": 52, "to": 36, "promotion": 0, "seq": 3},
        ) == "OK|4"
        state = request(
            port, "POST", "/api/state", {"token": white[1]}
        ).split("|")
        assert state[2] == "ACTIVE" and state[3] == "1"
        assert state[8][28] == "P" and state[8][36] == "p"
        request(
            port,
            "POST",
            "/api/move",
            {"token": white[1], "from": 12, "to": 36, "promotion": 0, "seq": 4},
            expected=422,
        )

        quick_one = request(port, "POST", "/api/match", {}).split("|")
        quick_two = request(port, "POST", "/api/match", {}).split("|")
        assert quick_one[4] == "WAITING"
        assert quick_two[4] == "ACTIVE" and quick_one[2] == quick_two[2]

        mate_white = request(port, "POST", "/api/create", {}).split("|")
        mate_black = request(
            port, "POST", "/api/join", {"code": mate_white[2]}
        ).split("|")
        for token, source, target, sequence in (
            (mate_white[1], 13, 21, 2),
            (mate_black[1], 52, 36, 3),
            (mate_white[1], 14, 30, 4),
            (mate_black[1], 59, 31, 5),
        ):
            assert request(
                port,
                "POST",
                "/api/move",
                {"token": token, "from": source, "to": target,
                 "promotion": 0, "seq": sequence},
            ) == f"OK|{sequence + 1}"
        finished = request(
            port, "POST", "/api/state", {"token": mate_white[1]}
        ).split("|")
        assert finished[2] == "FINISHED" and finished[11] == "-1"

        request(port, "POST", "/api/leave", {"token": white[1]})
        print("Knight Forge server smoke tests: all passed")
    finally:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)
        temporary_database.cleanup()


if __name__ == "__main__":
    main()

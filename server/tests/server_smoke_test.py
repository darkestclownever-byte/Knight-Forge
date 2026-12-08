#!/usr/bin/env python3
"""Small localhost integration test for the C multiplayer service."""

from __future__ import annotations

import http.client
import os
from pathlib import Path
import socket
import subprocess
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


def main() -> None:
    with socket.socket() as reserve:
        reserve.bind(("127.0.0.1", 0))
        port = reserve.getsockname()[1]

    environment = os.environ.copy()
    environment["CHESS_BIND"] = "127.0.0.1"
    environment["CHESS_PORT"] = str(port)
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

        white = request(port, "POST", "/api/create", {}).split("|")
        assert white[0] == "SESSION" and white[3] == "1" and white[4] == "WAITING"
        waiting_state = request(
            port, "POST", "/api/state", {"token": white[1]}
        ).split("|")
        assert waiting_state[0] == "STATE" and waiting_state[2] == "WAITING"
        assert len(waiting_state[8]) == 64

        black = request(port, "POST", "/api/join", {"code": white[2]}).split("|")
        assert black[0] == "SESSION" and black[3] == "-1" and black[4] == "ACTIVE"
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


if __name__ == "__main__":
    main()

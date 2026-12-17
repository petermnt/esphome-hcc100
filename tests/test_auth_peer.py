"""Run the upstream reader and the native client against the pinned simulated controller."""

import asyncio
import importlib.util
import json
import os
from collections import deque
from datetime import UTC, datetime, timedelta
from pathlib import Path
from types import SimpleNamespace

import pytest
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec
from hcc100_ble import Hcc100Client, Hcc100Error
from hcc100_ble.framing import HANDSHAKE


def load_controller():
    path = Path(__file__).parent / "reference/tests/conftest.py"
    spec = importlib.util.spec_from_file_location("upstream_controller", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


controller = load_controller()


async def native_connect(peer, pin=None, now=None, *, polls=0, snapshots=None, refresh_on_poll=0):
    """Relay synthetic GATT writes and notifications, including individual RCP fragments."""
    binary = os.environ["HCC100_AUTH_DRIVER"]
    now = now or datetime.now(UTC)
    process = await asyncio.create_subprocess_exec(
        binary,
        pin or "-",
        str(int(now.timestamp())),
        str(peer.payload_limit),
        str(polls),
        str(refresh_on_poll),
        stdin=asyncio.subprocess.PIPE,
        stdout=asyncio.subprocess.PIPE,
    )
    await peer.connect()
    notifications = deque()
    await peer.start_notify(notifications.append)
    try:
        async with asyncio.timeout(5):
            while True:
                line = (await process.stdout.readline()).decode().strip()
                label, _, data = line.partition(" ")
                if label == "FRAME":
                    await peer.write(bytes.fromhex(data))
                elif label == "SNAPSHOT":
                    assert snapshots is not None
                    snapshots.append(json.loads(data))
                elif label == "WAIT":
                    if not notifications:
                        # The native session requested another notification. Test where it stopped.
                        result = ("waiting", data)
                        break
                    process.stdin.write(notifications.popleft().hex().encode() + b"\n")
                    await process.stdin.drain()
                elif label in ("READY", "ERROR"):
                    result = (label.lower(), data)
                    break
                else:
                    pytest.fail(
                        f"Unexpected native driver output {line!r}, status {process.returncode}"
                    )
            process.stdin.close()
            assert await process.wait() == 0
            return result
    finally:
        if process.returncode is None:
            process.kill()
            await process.wait()
        await peer.disconnect()


async def python_connect(peer, pin=None):
    client = Hcc100Client(peer, expected_fingerprint=pin, timeout=0.2)
    try:
        info = await client.open()
        assert client.ready
        return info
    finally:
        await client.close()


@pytest.mark.asyncio
@pytest.mark.parametrize("limit", [16, 178])
async def test_interoperability_and_fresh_keys(limit):
    peer = controller.FakeTransport(payload_limit=limit)
    info = await python_connect(peer)
    expected = peer.certificate.fingerprint(hashes.SHA256()).hex()
    assert info.model == "HCC100" and info.certificate_fingerprint == expected
    for pin in (None, info.certificate_fingerprint):
        assert await native_connect(peer, pin) == ("ready", expected)
    assert len(set(peer.client_points)) == 3
    assert peer.commands == [{"Cmd": "GetDeviceInfo"}] * 3


@pytest.mark.asyncio
@pytest.mark.parametrize("curve", [ec.SECP256K1, ec.SECP384R1])
async def test_certificate_requires_p256(monkeypatch, curve):
    # Keep the correct controller identity but vary the curve family or bit length.
    with monkeypatch.context() as patch:
        patch.setattr(controller, "ec", SimpleNamespace(generate_private_key=ec.generate_private_key, SECP256R1=curve))
        peer = controller.FakeTransport()
    assert (await native_connect(peer))[0] == "error"
    assert not peer.client_points


@pytest.mark.asyncio
async def test_wrong_pin_prevents_key_exchange():
    peer = controller.FakeTransport()
    wrong_pin = "00" * 32
    with pytest.raises(Hcc100Error):
        await python_connect(peer, wrong_pin)
    assert (await native_connect(peer, wrong_pin))[0] == "error"
    assert not peer.client_points and not peer.commands


@pytest.mark.asyncio
@pytest.mark.parametrize("fault", ["serial", "confirmation"])
async def test_invalid_controller_proof(fault):
    peer = controller.FakeTransport()
    original_reply = peer._reply

    def reply(payload, flags):
        if flags == HANDSHAKE:
            if fault == "serial" and len(payload) > 36:
                payload = payload[:5] + bytes([payload[5] ^ 1]) + payload[6:]
            elif fault == "confirmation" and len(payload) == 36:
                payload = payload[:-1]
        original_reply(payload, flags)

    peer._reply = reply
    with pytest.raises(Hcc100Error):
        await python_connect(peer)
    assert (await native_connect(peer))[0] == "error"
    assert len(peer.client_points) == (2 if fault == "confirmation" else 0)
    assert not peer.commands


@pytest.mark.asyncio
@pytest.mark.parametrize("days", [-2, 400])
async def test_certificate_validity_window(days):
    peer = controller.FakeTransport()
    now = datetime.now(UTC) + timedelta(days=days)
    assert (await native_connect(peer, now=now))[0] == "error"
    assert not peer.client_points


@pytest.mark.asyncio
@pytest.mark.parametrize("fault", ["model", "session", "trailing_data", "missing_complete"])
async def test_encrypted_reply_required_for_readiness(monkeypatch, fault):
    # Vary only the simulated controller's response body before its real encryption.
    # The upstream client and native client still negotiate separate real sessions.
    def dumps(body, **kwargs):
        if fault == "model":
            body["Cfg"][0]["Model"] = "other"
        elif fault == "session":
            body["Session"] = "unexpected"
        elif fault == "trailing_data":
            return json.dumps(body, **kwargs) + "{}"
        else:
            body["Cfg"] = [item for item in body["Cfg"] if item["Cmd"] != "Complete"]
        return json.dumps(body, **kwargs)

    monkeypatch.setattr(
        controller, "json", SimpleNamespace(loads=json.loads, dumps=dumps)
    )
    peer = controller.FakeTransport()
    with pytest.raises((Hcc100Error, TimeoutError)):
        await python_connect(peer)
    result = await native_connect(peer)
    assert result[0] == ("waiting" if fault == "missing_complete" else "error")
    assert peer.commands == [{"Cmd": "GetDeviceInfo"}] * 2


@pytest.mark.asyncio
async def test_complete_in_separate_encrypted_message(monkeypatch):
    peer = controller.FakeTransport()
    separate = []
    original_reply = peer._reply

    def dumps(body, **kwargs):
        body["Cfg"].remove({"Cmd": "Complete"})
        complete = {"Session": body["Session"], "Cfg": [{"Cmd": "Complete"}]}
        separate.append(json.dumps(complete, **kwargs).encode() + b"\x00")
        return json.dumps(body, **kwargs)

    def reply(payload, flags):
        original_reply(payload, flags)
        if separate:
            original_reply(peer.cipher.transform(separate.pop()), flags)

    monkeypatch.setattr(
        controller, "json", SimpleNamespace(loads=json.loads, dumps=dumps)
    )
    peer._reply = reply
    info = await python_connect(peer)
    assert await native_connect(peer) == ("ready", info.certificate_fingerprint)
    assert not separate

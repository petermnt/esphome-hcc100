"""Compare complete read-only snapshots and wire commands to the pinned Python reader."""

import json
from dataclasses import asdict
from types import SimpleNamespace

import pytest
from cryptography.hazmat.primitives import hashes
from hcc100_ble import Hcc100Client, Hcc100Error
from hcc100_ble.framing import ENCRYPTED

from test_auth_peer import controller, native_connect


def snapshot(state):
    return {
        "firmware": state.device.firmware,
        "zones": [
            {**asdict(zone), "open_count": zone.open_count, "outputs_open": zone.outputs_open,
             "masks_consistent": zone.masks_consistent}
            for zone in state.zones.values()
        ],
        "system": asdict(state.system) if state.system else None,
    }


def change_replies(monkeypatch, peer, mutate):
    """Adjust plaintext fixtures before the upstream peer encrypts and frames them."""
    def dumps(body, **kwargs):
        mutate(peer.commands[-1], body)
        return json.dumps(body, **kwargs)

    monkeypatch.setattr(controller, "json", SimpleNamespace(loads=json.loads, dumps=dumps))


async def compare_reads(peer, count=1):
    pin = peer.certificate.fingerprint(hashes.SHA256()).hex()
    client = Hcc100Client(peer, expected_fingerprint=pin, timeout=0.2)
    try:
        expected = [snapshot(await client.read_state()) for _ in range(count)]
        assert client.ready
    finally:
        await client.close()
    commands = list(peer.commands)
    peer.commands.clear()
    result = []
    assert await native_connect(peer, pin, polls=count, snapshots=result) == ("ready", pin)
    assert result == expected
    assert peer.commands == commands
    assert {cmd["Cmd"] for cmd in commands} <= {"GetDeviceInfo", "GetName", "GetList"}
    assert len(peer.client_points) == len(set(peer.client_points)) == 2
    return result


@pytest.mark.asyncio
@pytest.mark.parametrize("limit", [16, 178])
async def test_two_snapshots_one_session(monkeypatch, limit):
    peer = controller.FakeTransport(payload_limit=limit)

    def mutate(cmd, body):
        zone = cmd.get("ZoneID")
        if cmd["Cmd"] == "GetName":
            body["Cfg"][0].update(ZoneID=[1, 8], ZoneName=["Bureau étage", "Guest"])
        elif cmd["Cmd"] == "GetList" and zone is not None:
            cycle = sum(c.get("IDs") == [224] and c.get("ZoneID") == 1 for c in peer.commands)
            assignments = ({1: 3, 8: 1 << 19} if cycle == 1 else {5: 0x21, 8: 1 << 19})
            values = {
                224: assignments.get(zone, 0),
                230: -0.5 if zone == 5 else 21.75 + cycle,
                231: 100.0 if zone == 5 else 22.5,
                229: 0 if zone == 8 else 42.5,
                238: {1: 1, 5: 0x21}.get(zone, 0),
                241: {1: 2, 8: 1 << 19}.get(zone, 0),
            }
            for item in body["Cfg"]:
                if item.get("ID") in values:
                    item["Val"] = values[item["ID"]]

    change_replies(monkeypatch, peer, mutate)
    first, second = await compare_reads(peer, 2)
    assert [(z["name"], z["open_count"]) for z in first["zones"]] == [
        ("Bureau étage", 1), ("Guest", 0)
    ]
    assert [(z["name"], z["open_count"]) for z in second["zones"]] == [
        ("Zone 5", 2), ("Guest", 0)
    ]
    assert sum(cmd["Cmd"] == "GetName" for cmd in peer.commands) == 1


@pytest.mark.asyncio
async def test_zone_names_refresh_in_the_same_session(monkeypatch):
    peer = controller.FakeTransport()

    def mutate(cmd, body):
        if cmd["Cmd"] != "GetName":
            return
        assert cmd["ZoneID"] == list(range(1, 9))
        name_request = sum(c["Cmd"] == "GetName" for c in peer.commands)
        if name_request == 1:
            body["Cfg"][0].update(ZoneID=[1, 8], ZoneName=["Study", "Workshop"])
        else:
            # The active zone now lacks a label. Two reply items carry other room names.
            body["Cfg"][:1] = [
                {"Cmd": "GetName", "ZoneID": [7], "ZoneName": [""]},
                {"Cmd": "GetName", "ZoneID": [8], "ZoneName": ["Atelier étage"]},
            ]

    change_replies(monkeypatch, peer, mutate)
    results = []
    kind, _ = await native_connect(peer, polls=4, snapshots=results, refresh_on_poll=3)
    assert kind == "ready"
    assert len(peer.client_points) == 1
    assert sum(cmd["Cmd"] == "GetName" for cmd in peer.commands) == 2
    assert [result["zones"][0]["name"] for result in results] == ["Study", "Study", "Zone 1", "Zone 1"]
    first = ["Study", None, None, None, None, None, None, "Workshop"]
    refreshed = [None, None, None, None, None, None, "", "Atelier étage"]
    assert [result["controller_zone_names"] for result in results] == [first, first, refreshed, refreshed]


@pytest.mark.asyncio
@pytest.mark.parametrize("failed_read", [1, 2])
@pytest.mark.parametrize("rejected", [False, True])
async def test_unavailable_scheduled_names_keep_polling(monkeypatch, failed_read, rejected):
    peer = controller.FakeTransport()

    def mutate(cmd, body):
        if cmd["Cmd"] != "GetName":
            return
        if sum(c["Cmd"] == "GetName" for c in peer.commands) == failed_read:
            items = []
            if rejected:
                # A partial label accompanying the error must not escape the failed read.
                items = [{"Cmd": "GetName", "ZoneID": [1], "ZoneName": ["Partial"]}, {"Cmd": "Error"}]
            body["Cfg"] = [*items, {"Cmd": "Complete"}]
        else:
            body["Cfg"][0].update(ZoneID=[1], ZoneName=["Office"])

    change_replies(monkeypatch, peer, mutate)
    results = []
    kind, _ = await native_connect(peer, polls=4, snapshots=results, refresh_on_poll=3)
    assert kind == "ready" and len(peer.client_points) == 1
    assert sum(c["Cmd"] == "GetName" for c in peer.commands) == 2
    assert len(results) == 4
    for index, result in enumerate(results):
        failed = index // 2 + 1 == failed_read
        assert result["zone_names_rejected"] == (failed and rejected)
        assert result["controller_zone_names"][0] == (None if failed else "Office")
        assert result["zones"][0]["temperature"] is not None


@pytest.mark.asyncio
async def test_explicit_names_preserve_reference_error_handling(monkeypatch):
    peer = controller.FakeTransport()

    def mutate(cmd, body):
        if cmd["Cmd"] == "GetName":
            body["Cfg"] = [{"Cmd": "Error"}, {"Cmd": "Complete"}]

    change_replies(monkeypatch, peer, mutate)
    client = Hcc100Client(peer)
    try:
        with pytest.raises(Hcc100Error):
            await client.read_state()
    finally:
        await client.close()
    snapshots = []
    kind, detail = await native_connect(peer, polls=1, snapshots=snapshots)
    assert kind == "error" and snapshots == []
    assert detail.endswith("[Zone names (1-8)]")


@pytest.mark.asyncio
@pytest.mark.parametrize("system", ["partial", "absent", "invalid"])
async def test_unavailable_values_do_not_leak_into_other_readings(monkeypatch, system):
    peer = controller.FakeTransport()
    if system == "partial":
        # One omitted ID makes the whole group unavailable, as in the Python reader.
        del peer.system_values[237]
        peer.system_values[247] = 327.67
    elif system == "absent":
        peer.system_values.clear()
    else:
        peer.system_values.update({235: 1.0, 248: True, 236: "35", 237: None,
                                   245: 327.67, 247: -40, 244: 151, 215: 150})

    def mutate(cmd, body):
        if cmd.get("ZoneID") != 1 or cmd["Cmd"] != "GetList":
            return
        for item in body["Cfg"]:
            if item.get("ID") in (229, 230, 231, 238, 241):
                item["Val"] = {229: -1, 230: False, 231: 101, 238: 1, 241: 3}[item["ID"]]

    change_replies(monkeypatch, peer, mutate)
    result, = await compare_reads(peer)
    zone, = result["zones"]
    assert all(zone[k] is None for k in ("temperature", "setpoint", "demand", "open_count"))
    if system == "absent":
        assert result["system"] is None
    elif system == "partial":
        assert result["system"]["outdoor_temp"] is None and result["system"]["pump"] is None
        assert result["system"]["supply_temp"] == 40
    else:
        assert result["system"]["pump"] is None and result["system"]["mode"] is None
        assert result["system"]["outdoor_temp"] == -40 and result["system"]["max_supply_temp"] == 150


def split_reply(monkeypatch, peer, parameter_ids, first):
    deferred = []
    original_reply = peer._reply

    def mutate(cmd, body):
        if cmd.get("IDs") == parameter_ids:
            # Split the logical response over two encrypted documents, each of
            # which the normal peer writer can further split into RCP fragments.
            leading, trailing = first(body["Cfg"])
            deferred.append(json.dumps({"Session": body["Session"], "Cfg": trailing}).encode())
            body["Cfg"] = leading

    def reply(payload, flags):
        original_reply(payload, flags)
        if deferred:
            original_reply(peer.cipher.transform(deferred.pop()), ENCRYPTED)

    change_replies(monkeypatch, peer, mutate)
    monkeypatch.setattr(peer, "_reply", reply)


@pytest.mark.asyncio
async def test_multi_message_parameter_group(monkeypatch):
    peer = controller.FakeTransport()
    split_reply(monkeypatch, peer, [230, 231, 232], lambda items: (items[:1], items[1:]))
    await compare_reads(peer)


@pytest.mark.asyncio
async def test_optional_system_command_rejected_then_completed(monkeypatch):
    peer = controller.FakeTransport()
    split_reply(monkeypatch, peer, [244, 215], lambda _: ([{"Cmd": "Error"}], [{"Cmd": "Complete"}]))
    client = Hcc100Client(peer)
    try:
        expected = snapshot(await client.read_state())
    finally:
        await client.close()
    assert expected["zones"] and expected["system"]["max_supply_temp"] is None
    assert expected["system"]["supply_temp"] == 40
    # The native reader saw the complete encrypted rejection and can safely
    # retain stream alignment for the next poll.
    snapshots = []
    result, _ = await native_connect(peer, polls=2, snapshots=snapshots)
    assert result == "ready"
    assert snapshots == [expected, expected]


@pytest.mark.asyncio
@pytest.mark.parametrize("fault", ["missing_id", "wrong_zone", "error", "wrong_session", "no_complete"])
async def test_failed_zone_request_never_publishes_a_partial_snapshot(monkeypatch, fault):
    peer = controller.FakeTransport()

    def mutate(cmd, body):
        if cmd.get("IDs") != [229, 238] or cmd.get("ZoneID") != 1:
            return
        if fault == "missing_id":
            body["Cfg"].pop(0)
        elif fault == "wrong_zone":
            body["Cfg"][0]["ZoneID"] = 2
        elif fault == "error":
            body["Cfg"] = [{"Cmd": "Error"}]
        elif fault == "wrong_session":
            body["Session"] = "unexpected"
        else:
            body["Cfg"].pop()  # The real transport must time out waiting for Complete.

    change_replies(monkeypatch, peer, mutate)
    client = Hcc100Client(peer, timeout=0.1)
    try:
        with pytest.raises((Hcc100Error, TimeoutError)):
            await client.read_state()
    finally:
        await client.close()
    snapshots = []
    kind, detail = await native_connect(peer, polls=1, snapshots=snapshots)
    assert kind == ("waiting" if fault == "no_complete" else "error")
    request = "Zone 1 demand and open outputs (229, 238)"
    if kind == "waiting":
        assert detail == request
    else:
        assert detail.endswith(f"[{request}]")
    assert snapshots == []


@pytest.mark.asyncio
@pytest.mark.parametrize(
    "ids,zone,description",
    [
        ([224], 8, "Zone 8 assigned outputs (224)"),
        ([230, 231, 232], 1, "Zone 1 temperature and setpoint (230, 231, 232)"),
        ([241, 254], 1, "Zone 1 closed outputs (241, 254)"),
        ([235, 248, 236, 237], None, "System status (235, 248, 236, 237)"),
        ([245, 247], None, "Supply and outdoor temperatures (245, 247)"),
        ([244, 215], None, "Supply temperature limits (244, 215)"),
    ],
)
async def test_failed_request_identifies_the_wire_command(monkeypatch, ids, zone, description):
    peer = controller.FakeTransport()

    def mutate(cmd, body):
        if cmd.get("IDs") == ids and cmd.get("ZoneID") == zone:
            body["Session"] = "unexpected"

    change_replies(monkeypatch, peer, mutate)
    kind, detail = await native_connect(peer, polls=1)
    assert kind == "error"
    assert detail == f"Unexpected application envelope [{description}]"

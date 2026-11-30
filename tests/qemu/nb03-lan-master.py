"""Exercise the Northbound Modbus listener through the private QEMU peer TAPs."""

import json
import os
from contextlib import ExitStack
from pathlib import Path
import socket
import struct
import sys
import time


def wait_phase(serial, phase):
    marker = f"NB03_LAN_PHASE {phase}"
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        if serial.exists():
            lines = serial.read_text(errors="replace").splitlines()
            if marker in lines:
                return
            if any(line.startswith("WAN_LAN_GUEST_EXIT=") for line in lines):
                raise RuntimeError(f"guest stopped before phase {phase}")
        time.sleep(0.02)
    raise RuntimeError(f"guest did not announce phase {phase}")


def exact(peer, count):
    data = bytearray()
    while len(data) < count:
        chunk = peer.recv(count - len(data))
        if not chunk:
            raise RuntimeError("short Modbus reply")
        data.extend(chunk)
    return bytes(data)


def read(peer, transaction, unit, function, address, quantity):
    return exchange(peer, transaction, unit, struct.pack("!BHH", function, address, quantity))


def exchange(peer, transaction, unit, pdu):
    peer.sendall(struct.pack("!HHHB", transaction, 0, len(pdu) + 1, unit) + pdu)
    received_id, protocol, length, received_unit = struct.unpack("!HHHB", exact(peer, 7))
    assert (received_id, protocol, received_unit) == (transaction, 0, unit)
    assert 2 <= length <= 254
    return exact(peer, length - 1)


def connect(target, source):
    return socket.create_connection(target, timeout=1.5, source_address=(source, 0))


def solarbk_number(words, address, size=2, signed=False):
    payload = struct.pack(f"<{size}H", *words[address:address + size])
    return int.from_bytes(payload, "little", signed=signed)


def read_solarbk_header(config, master):
    unit = config["unit"]
    started = time.monotonic_ns()
    response = read(master, 100, unit, 4, 0, 61)
    elapsed_us = (time.monotonic_ns() - started) // 1000
    assert response[:2] == b"\x04\x7a"
    words = struct.unpack("!61H", response[2:])

    def number(address, size=2, signed=False):
        return solarbk_number(words, address, size, signed)

    assert response[2:22] == b"BELINK V3".ljust(20, b"\0")
    assert response[22:42] == config["serial"].encode("ascii").ljust(20, b"\0")
    assert words[20] == 42 and number(21) > 0
    assert number(23) == 28000 and number(27) == 1 and number(29, 4) == 74565, words[21:36]
    assert words[33:36] == (1, 2, 0) and number(36) == config["production_capacity_w"], words[33:38]
    assert words[42] == (0x01C4 if "control" in config else 0x00C4) and number(56, signed=True) == 28000
    assert number(59, signed=True) == -2500 and words[58] == 0
    assert read(master, 101, unit, 4, 60, 1) == b"\x04\x02\xff\xff"
    assert read(master, 102, unit, 4, 60, 2) == b"\x04\x04\xff\xff\x00\x00"
    if "control" in config:
        assert read(master, 103, unit, 3, 16, 4) == b"\x03\x08" + bytes(8)
        assert read(master, 104, unit, 6, 20, 1) == b"\x86\x02"
    else:
        assert read(master, 103, unit, 3, 16, 4) == b"\x83\x01"
        assert read(master, 104, unit, 6, 1, 1) == b"\x86\x01"
    assert read(master, 105, unit, 4, 0, 0) == b"\x84\x03"
    return {"unit": unit, "live_transactions": 6, "header_read_us": elapsed_us, "pv_w": number(56, signed=True),
            "pcs_measured_w": number(45, signed=True), "pcc_import_w": number(59, signed=True),
            "daily_kwh": number(27), "total_kwh": number(29, 4)}


def read_solarbk_devices(master, unit):
    def block(transaction, address, count):
        response = read(master, transaction, unit, 4, address, count)
        assert response[:2] == bytes((4, 2 * count)), response[:2]
        return struct.unpack(f"!{count}H", response[2:])

    started = time.monotonic_ns()
    inverter = block(107, 100, 120)
    meter = block(108, 3700, 120)
    pair_us = (time.monotonic_ns() - started) // 1000
    assert struct.pack("!10H", *inverter[:10]) == b"sg33cx".ljust(20, b"\0")
    assert inverter[20:22] == (14, 1)
    assert solarbk_number(inverter, 24) == 1 and solarbk_number(inverter, 26) == 74565
    assert solarbk_number(inverter, 28, signed=True) == 28000
    assert inverter[41] == 230 and inverter[44] == 50 and inverter[58] == 0
    assert meter[20:22] == (38, 1) and meter[110] == 2
    assert solarbk_number(meter, 32) == 230 and solarbk_number(meter, 46, signed=True) == 50
    assert solarbk_number(meter, 48, signed=True) == -2500
    assert solarbk_number(meter, 82, signed=True) == 1250
    crossing = block(109, 3818, 52)
    assert crossing[:2] == (0, 0)
    assert struct.pack("!10H", *crossing[2:12]) == b"schneider.pm5300".ljust(20, b"\0")
    assert crossing[22:24] == (38, 1) and solarbk_number(crossing, 50, signed=True) == -2000
    assert block(110, 98, 5) == (0, 0, *inverter[:3])
    assert block(111, 5649, 1) == (0,)
    assert read(master, 112, unit, 4, 5649, 2) == b"\x84\x02"
    return {"device_transactions": 6, "device_pair_us": pair_us, "last_address": 5649,
            "inverter_code": inverter[20], "meter_code": meter[20], "meter_role": meter[110],
            "meter_energy_imported_wh": solarbk_number(meter, 82, signed=True)}


def exercise_control(config, serial, target):
    legacy, current = config["legacy_unit"], config["current_unit"]
    source = config["writer_address"]
    transaction = 12

    def request(peer, unit, pdu):
        nonlocal transaction
        response = exchange(peer, transaction, unit, pdu)
        transaction += 1
        return response

    def word(peer, unit, function, address, value):
        return request(peer, unit, struct.pack("!BHH", function, address, value))

    def maximum(peer, unit, address, value):
        return request(peer, unit, struct.pack("!BHHBf", 16, address, 2, 4, value))

    def holding(peer, unit, address):
        return word(peer, unit, 3, address, 2)

    def float_reply(function, value):
        return bytes((function, 4)) + struct.pack("!f", value)

    def wait_value(poll, expected):
        deadline = time.monotonic() + 1.4
        while time.monotonic() < deadline:
            observed = poll()
            if observed == expected:
                return
            time.sleep(0.01)
        raise AssertionError((observed.hex(), expected.hex()))

    wait_phase(serial, "control_wait")
    with connect(target, source) as writer:
        assert holding(writer, current, 13) == float_reply(3, 5)
        assert maximum(writer, current, 13, 12.5) == b"\x10\x00\x0d\x00\x02"
        assert holding(writer, current, 13) == float_reply(3, 5)
        with connect(target, source) as competing:
            assert maximum(competing, legacy, 13, 25.0) == b"\x90\x06"

        wait_phase(serial, "control_committed")
        assert holding(writer, current, 13) == float_reply(3, 12.5)
        assert holding(writer, legacy, 13) == float_reply(3, 31.25)
        with connect(target, config["unprivileged_peer"]) as reader:
            assert holding(reader, current, 13) == float_reply(3, 12.5)
            assert maximum(reader, current, 13, 9.0) == b"\x90\x01"
        assert word(writer, current, 5, 11, 0) == b"\x05\x00\x0b\x00\x00"
        wait_value(lambda: word(writer, current, 1, 11, 2), b"\x01\x01\x00")
        assert maximum(writer, current, 13, 9.0) == b"\x90\x04"
        assert maximum(writer, legacy, 13, 25.0) == b"\x10\x00\x0d\x00\x02"
        wait_value(lambda: holding(writer, current, 13), float_reply(3, 10))
        assert word(writer, current, 4, 501, 2) == float_reply(4, 0)
        assert word(writer, current, 5, 11, 0xff00) == b"\x05\x00\x0b\xff\x00"
        wait_value(lambda: word(writer, current, 4, 501, 2), float_reply(4, 10))
        assert word(writer, current, 6, 13, 0x4148) == b"\x06\x00\x0d\x41\x48"

    wait_phase(serial, "control_expiring")
    with connect(target, source) as next_writer:
        assert word(next_writer, current, 6, 14, 0) == b"\x86\x03"
        assert maximum(next_writer, current, 13, 8.0) == b"\x10\x00\x0d\x00\x02"
        wait_phase(serial, "control_expired")
        assert holding(next_writer, current, 13) == float_reply(3, 10)
        assert maximum(next_writer, current, 13, 6.0) == b"\x10\x00\x0d\x00\x02"
    wait_phase(serial, "control_revoked")
    with connect(target, source) as reconnected:
        assert holding(reconnected, current, 13) == float_reply(3, 10)
    return transaction - 12


def exercise_solarbk_control(config, serial, target):
    unit = config["solarbk"]["unit"]
    writer_address = config["writer_address"]
    transaction = 120

    def command(peer, pdu, unit_id=unit):
        nonlocal transaction
        reply = exchange(peer, transaction, unit_id, pdu)
        transaction += 1
        return reply

    def words(peer, function, address, quantity):
        return command(peer, struct.pack("!BHH", function, address, quantity))

    def packed(pv, pcs):
        return struct.pack("!HHHH", pv & 0xffff, pv >> 16, pcs & 0xffff, (pcs >> 16) & 0xffff)

    def set_words(peer, address, payload):
        return command(peer, struct.pack("!BHHB", 16, address, len(payload) // 2, len(payload)) + payload)

    def targets(peer, pv, pcs):
        return words(peer, 3, 16, 4) == b"\x03\x08" + packed(pv, pcs)

    wait_phase(serial, "solarbk_control")
    with connect(target, config["unprivileged_peer"]) as reader:
        assert words(reader, 6, 2, 3) == b"\x86\x01"
    with connect(target, writer_address) as writer:
        assert words(writer, 3, 2, 1) == b"\x03\x02\x00\x04"
        assert targets(writer, 0, 0)
        assert words(writer, 3, 19, 2) == b"\x83\x02"
        assert set_words(writer, 16, packed(26000, -500)) == b"\x90\x04"
        assert words(writer, 6, 2, 3) == b"\x06\x00\x02\x00\x03"

        wait_phase(serial, "solarbk_armed")
        assert set_words(writer, 16, packed(26000, -2500)) == b"\x90\x04"
        with connect(target, writer_address) as competing:
            pdu = struct.pack("!BHH", 5, 11, 0xff00)
            assert command(competing, pdu, config["current_unit"]) == b"\x85\x06"
        assert set_words(writer, 16, packed(26000, -500)) == b"\x10\x00\x10\x00\x04"
        assert targets(writer, 0, 0)
        assert words(writer, 4, 42, 1) == b"\x04\x02\x01\xc5"

        wait_phase(serial, "solarbk_pair")
        assert targets(writer, 26000, -500)
        assert words(writer, 4, 42, 1) == b"\x04\x02\x01\xc7"
        assert words(writer, 4, 51, 4) == b"\x04\x08" + bytes(8)
        assert set_words(writer, 3, packed(22000, 0)[:4]) == b"\x90\x04"
        assert set_words(writer, 18, packed(0, -600)[4:]) == b"\x10\x00\x12\x00\x02"

        wait_phase(serial, "solarbk_split")
        assert targets(writer, 26000, -600)
        assert words(writer, 3, 20, 1) == b"\x03\x02\x00\x00"

        wait_phase(serial, "solarbk_lost")
        assert targets(writer, 0, 0)
        assert set_words(writer, 16, packed(26000, -500)) == b"\x90\x04"

        wait_phase(serial, "solarbk_restored")
        assert targets(writer, 0, 0)
        assert set_words(writer, 18, packed(0, -300)[4:]) == b"\x10\x00\x12\x00\x02"
        wait_phase(serial, "solarbk_pcs_only")
        assert targets(writer, 1_000_000_000, -300)

    wait_phase(serial, "solarbk_closed")
    with connect(target, writer_address) as reconnected:
        assert targets(reconnected, 0, 0)
    return {"transactions": transaction - 120, "pair_pv_w": 26000, "pair_pcs_w": -500,
            "split_pcs_w": -600, "lease_shared_with_evn": True, "missing_feedback_cleared": True,
            "disconnect_cleared": True, "actuator_readback_unverified": True}


def main(config, serial):
    target = (config["address"], config["port"])
    legacy, current = config["legacy_unit"], config["current_unit"]
    solarbk = None
    wait_phase(serial, "live")
    with ExitStack() as connections:
        slow = None
        if "iec104" not in config:
            slow = connections.enter_context(connect(target, "198.51.100.3"))
            slow.sendall(b"\x12\x34\x00")
        master = connections.enter_context(connect(target, "198.51.100.3"))
        try:
            with socket.create_connection(("192.0.2.20", target[1]), timeout=0.25,
                                          source_address=("192.0.2.1", 0)):
                raise AssertionError("LAN-only server accepted the WAN connection")
        except (ConnectionRefusedError, TimeoutError):
            pass
        started = time.monotonic_ns()
        old = read(master, 1, legacy, 4, 1, 24)
        new = read(master, 2, current, 4, 1, 24)
        pair_us = (time.monotonic_ns() - started) // 1000
        assert old == new and len(new) == 50 and new[:2] == b"\x04\x30", new
        fields = struct.unpack("!12f", new[2:])
        assert fields[0] == 2.5 and 27 <= fields[1] <= 30 and 229 <= fields[4] <= 230, fields
        assert read(master, 3, legacy, 4, 1, 1) == b"\x04\x02\x40\x20"
        assert read(master, 4, current, 4, 501, 2) == b"\x04\x04\x40\xa0\x00\x00"
        assert read(master, 5, current, 2, 101, 2) == b"\x02\x01\x01"
        assert read(master, 6, legacy, 2, 101, 2) == b"\x82\x01"
        assert read(master, 7, 247, 4, 1, 2) == b"\x84\x0b"
        assert read(master, 8, current, 4, 24, 2) == b"\x84\x02"
        if "writer_address" in config:
            assert read(master, 9, current, 6, 17, 1) == b"\x86\x02"
        else:
            assert read(master, 9, current, 6, 13, 1) == b"\x86\x01"
        if "solarbk" in config:
            solarbk = read_solarbk_header(config["solarbk"], master)
            solarbk.update(read_solarbk_devices(master, solarbk["unit"]))
        if slow is not None:
            assert slow.recv(1) == b""

    wait_phase(serial, "missing")
    with connect(target, "198.51.100.3") as master:
        assert read(master, 10, current, 4, 1, 2) == b"\x04\x04\x00\x00\x00\x00"
        assert read(master, 11, current, 2, 101, 2) == b"\x02\x01\x02"
        if solarbk is not None:
            assert read(master, 106, solarbk["unit"], 4, 59, 2) == b"\x04\x04\x00\x00\x00\x00"
            offline = read(master, 113, solarbk["unit"], 4, 3720, 30)
            assert offline == b"\x04\x3c\x00\x26" + bytes(58)
            solarbk.update(missing_transactions=2, missing_pcc_import_w=0, offline_meter_code=38)
    outcome = {"transactions": 11, "common_fc04_identical": True, "wan_denied": True,
               "missing_pcc_fault": True, "live_pair_us": pair_us}
    if slow is not None:
        outcome["slow_frame_timed_out"] = True
    if "writer_address" in config and "control" not in config.get("iec104", {}):
        outcome["control_transactions"] = exercise_control(config, serial, target)
        outcome["control_checked"] = True
    if solarbk is not None:
        if "control" in config["solarbk"]:
            solarbk["control"] = exercise_solarbk_control(config, serial, target)
        outcome["solarbk"] = solarbk
    if "iec104" in config:
        from nb03_iec104_master import exercise, exercise_control as exercise_iec104_control
        outcome["iec104"] = exercise(config, lambda phase: wait_phase(serial, phase))
        if "control" in config["iec104"]:
            outcome["iec104"]["control"] = exercise_iec104_control(config, lambda phase: wait_phase(serial, phase), exchange)
        if "archive" in config["iec104"]:
            from nb03_iec104_master import exercise_archive
            outcome["iec104"]["archive"] = exercise_archive(config, lambda phase: wait_phase(serial, phase),
                                                              int(os.environ["SBK_NB03_ARCHIVE_BOOT"]))
    print(json.dumps(outcome))


if __name__ == "__main__":
    main(json.loads(Path(sys.argv[1]).read_text()), Path(sys.argv[2]))

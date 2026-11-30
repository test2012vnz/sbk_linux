"""Drive IEC104 telemetry and session behavior on the isolated QEMU LAN."""

from datetime import datetime, timedelta, timezone
import socket
import struct
import time


class Peer:
    def __init__(self, sock):
        self.sock = sock
        self.sent = 0
        self.received = 0
        self.auto_ack = True

    def send_frame(self, control, asdu=b""):
        self.sock.sendall(bytes((0x68, len(control) + len(asdu))) + control + asdu)

    def exact(self, count):
        data = bytearray()
        while len(data) < count:
            chunk = self.sock.recv(count - len(data))
            if not chunk:
                raise EOFError("IEC104 peer closed")
            data.extend(chunk)
        return bytes(data)

    def frame(self):
        opcode, size = self.exact(2)
        assert opcode == 0x68 and 4 <= size <= 253, (opcode, size)
        frame = self.exact(size)
        control, asdu = frame[:4], frame[4:]
        if not control[0] & 1:
            seq, _ = struct.unpack("<HH", control)
            assert seq == self.received << 1
            self.received = (self.received + 1) % 32768
            if self.auto_ack:
                self.send_frame(struct.pack("<HH", 1, self.received << 1))
        elif control == b"\x43\x00\x00\x00":  # TESTFR act.
            self.send_frame(b"\x83\x00\x00\x00")
        return control, asdu

    def wait_for(self, predicate):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            control, asdu = self.frame()
            if predicate(control, asdu):
                return asdu
        raise AssertionError("IEC104 expected frame missing")

    def set_started(self, started):
        before, after = (7, 11) if started else (19, 35)
        self.send_frame(bytes((before, 0, 0, 0)))
        self.wait_for(lambda control, _: control == bytes((after, 0, 0, 0)))

    def gi(self, address, ioa=0, qoi=20):
        body = struct.pack("<BBBBH", 100, 1, 6, 0, address) + ioa.to_bytes(3, "little") + bytes((qoi,))
        self.send_asdu(body)

    def send_asdu(self, body):
        self.send_frame(struct.pack("<HH", self.sent << 1, self.received << 1), body)
        self.sent = (self.sent + 1) % 32768

    def asdu(self, cause, type_id):
        return self.wait_for(lambda _, asdu: len(asdu) >= 6 and asdu[0] == type_id and asdu[2] & 0x3f == cause)


def exercise_archive(config, wait, boot):
    options = config["iec104"]
    target = (config["address"], options["port"])
    source = options["archive"]["replay_address"]

    def telemetry(peer, expected):
        body = peer.asdu(1, 36)
        assert len(body) == 6 + 12 * 15 and body[1:4] == b"\x0c\x01\x00", body.hex()
        assert struct.unpack_from("<H", body, 4)[0] == options["common_address"]
        local = datetime.fromtimestamp((options["simulated_utc_at_start_ms"] - 360_000) / 1000,
                                       timezone.utc) + timedelta(seconds=expected - 1, minutes=options["utc_offset_minutes"])
        for index in range(12):
            point = body[6 + index * 15:21 + index * 15]
            assert int.from_bytes(point[:3], "little") == index + 1
            assert struct.unpack_from("<f", point, 3)[0] == (expected if index == 0 else 0.0)
            assert point[7] == (0 if index == 0 else 0x80)
            assert int.from_bytes(point[8:10], "little") == local.second * 1000
            assert (point[10], point[11], point[12] & 31, point[13], point[14]) == (
                local.minute, local.hour, local.day, local.month, local.year % 100), point.hex()

    def receive(phase, expected, checkpoint, reset=False, unacknowledged=None):
        wait(phase)
        with socket.create_connection(target, timeout=8, source_address=(source, 0)) as connection:
            peer = Peer(connection)
            peer.set_started(True)
            for value in expected:
                telemetry(peer, value)
            wait(checkpoint)
            if reset:
                peer.auto_ack = False
                if unacknowledged is not None:
                    telemetry(peer, unacknowledged)
                connection.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
            else:
                peer.set_started(False)

    if boot == 1:
        receive("archive_first", [2], "archive_first_ack", reset=True, unacknowledged=3)
        receive("archive_reconnect", [3], "archive_second_ack", reset=True)
        wait("archive_checkpointed")
        return {"boot": boot, "samples": [2, 3], "unacknowledged_sample_resent": 3, "tcp_resets": 2}
    assert boot == 2
    receive("archive_after_reboot", [4, 5, 6, 7], "archive_final_ack")
    wait("archive_restored")
    return {"boot": boot, "samples": [4, 5, 6, 7], "tcp_resets": 0}


def measurements(asdu, ca, live, limit_kw=5):
    assert asdu[1] == 13 and struct.unpack_from("<H", asdu, 4)[0] == ca
    assert len(asdu) == 6 + 13 * 8
    points = {}
    for index in range(13):
        at = 6 + index * 8
        ioa = int.from_bytes(asdu[at:at + 3], "little")
        points[ioa] = struct.unpack_from("<fB", asdu, at + 3)
    assert list(points) == list(range(1, 13)) + [501]
    assert points[1] == ((2.5, 0) if live else (0, 0x80)), points
    if live:
        assert 27 <= points[2][0] <= 30 and points[2][1] == 0
        assert points[3] == (0, 0x80) and points[501] == (limit_kw, 0), points
    else:
        assert all(item == (0, 0x80) for item in points.values())


def status(asdu, ca, live):
    assert asdu[1] == 2 and struct.unpack_from("<H", asdu, 4)[0] == ca and len(asdu) == 28
    assert asdu[6:10] == bytes((101, 0, 0, int(live)))
    assert asdu[17:21] == bytes((102, 0, 0, int(not live)))
    stamp = asdu[10:17]
    assert stamp == asdu[21:28] and stamp[2] & 0x80 == 0, asdu.hex()
    assert 0 <= stamp[3] <= 23 and 1 <= stamp[4] <= 31 and 1 <= stamp[5] <= 12


def interrogate(peer, ca, live, limit_kw=5):
    start = time.monotonic_ns()
    peer.gi(ca)
    activation = peer.asdu(7, 100)
    assert activation[2] == 7
    measurements(peer.asdu(20, 13), ca, live, limit_kw)
    status(peer.asdu(20, 30), ca, live)
    termination = peer.asdu(10, 100)
    assert termination[2] == 10
    return (time.monotonic_ns() - start) // 1000


def exercise(config, wait):
    options = config["iec104"]
    target = (config["address"], options["port"])
    ca = options["common_address"]

    def connect():
        return socket.create_connection(target, timeout=6, source_address=("198.51.100.3", 0))

    wait("iec104_live")
    with connect() as sock:
        master = Peer(sock)
        master.set_started(True)
        try:
            with socket.create_connection(("192.0.2.20", target[1]), timeout=0.25, source_address=("192.0.2.1", 0)):
                raise AssertionError("IEC104 listener accepted the WAN connection")
        except (ConnectionRefusedError, TimeoutError):
            pass
        live_us = interrogate(master, ca, True)
        master.gi(ca + 1)
        assert master.asdu(46, 100)[2] == (46 | 0x40)
        master.gi(ca, ioa=1)
        assert master.asdu(47, 100)[2] == (47 | 0x40)
        master.gi(ca, qoi=21)
        assert master.asdu(7, 100)[2] == (7 | 0x40)
        master.set_started(False)
        sock.settimeout(0.15)
        try:
            _, data = master.frame()
            assert not data, "unexpected ASDU after STOPDT confirmation"
        except TimeoutError:
            pass
        finally:
            sock.settimeout(6)
        master.set_started(True)

        with connect() as slow_socket:
            Peer(slow_socket).set_started(True)
            try:
                with connect() as overflow:
                    overflow.settimeout(0.2)
                    overflow.sendall(b"\x68\x04\x07\x00\x00\x00")
                    assert not overflow.recv(1), "connection cap admitted a third IEC104 client"
            except (ConnectionRefusedError, ConnectionResetError, TimeoutError):
                pass
            healthy_us = interrogate(master, ca, True)
            measurements(master.asdu(1, 13), ca, True)
            status(master.asdu(1, 30), ca, True)
            master.wait_for(lambda _, data: len(data) > 13 and data[0] == 13 and data[2] == 1 and data[13] == 0x80)
            wait("iec104_stale")
        stale_us = interrogate(master, ca, False)

    wait("iec104_restored")
    with connect() as sock:
        reconnected = Peer(sock)
        reconnected.set_started(True)
        restored_us = interrogate(reconnected, ca, True)
    return {"wan_denied": True, "stopdt": True, "session_cap": 2, "gi": 4, "negative_gi": 3,
            "live_gi_us": live_us, "healthy_with_slow_peer_gi_us": healthy_us,
            "stale_gi_us": stale_us, "reconnect_gi_us": restored_us}


def exercise_control(config, wait, modbus_exchange):
    options = config["iec104"]
    ca = options["common_address"]
    target = (config["address"], options["port"])
    modbus_target = (config["address"], config["port"])
    writer = options["control"]["writer_address"]
    count = 0

    def connect(address=writer):
        return socket.create_connection(target, timeout=6, source_address=(address, 0))

    def request(peer, ioa, value, select):
        nonlocal count
        kind = 45 if ioa == 11 else 50
        flag = 0x80 if select else 0
        payload = bytes((int(value) | flag,)) if ioa == 11 else struct.pack("<fB", value, flag)
        body = struct.pack("<BBBBH", kind, 1, 6, 0, ca) + ioa.to_bytes(3, "little") + payload
        peer.send_asdu(body)
        count += 1
        return body

    def confirm(peer, request_body, positive, terminal=False):
        def expect(cause, flags):
            reply = peer.asdu(cause, request_body[0])
            assert reply[2] == flags and reply[:2] == request_body[:2] and reply[3:] == request_body[3:], reply.hex()

        expect(7, 7 if positive else 0x47)
        if terminal:
            expect(10, 10)

    def select_execute(peer, ioa, value):
        confirm(peer, request(peer, ioa, value, True), True)
        confirm(peer, request(peer, ioa, value, False), True, terminal=True)

    wait("iec104_commands")
    with connect(config["unprivileged_peer"]) as denied_socket:
        denied = Peer(denied_socket)
        denied.set_started(True)
        confirm(denied, request(denied, 11, True, True), False)

    with connect() as sock:
        peer = Peer(sock)
        peer.set_started(True)
        confirm(peer, request(peer, 12, 12.5, False), False)
        confirm(peer, request(peer, 12, 12.5, True), True)
        confirm(peer, request(peer, 12, 11, False), False)
        confirm(peer, request(peer, 12, 12.5, False), False)
        select_execute(peer, 12, 12.5)
        unit = config["current_unit"]
        with socket.create_connection(modbus_target, timeout=5, source_address=(config["writer_address"], 0)) as modbus:
            readback = modbus_exchange(modbus, 1, unit, struct.pack("!BHH", 3, 13, 2))
            assert readback == b"\x03\x04" + struct.pack("!f", 12.5), readback.hex()
            write = modbus_exchange(modbus, 2, unit, struct.pack("!BHHBf", 16, 13, 2, 4, 9.0))
            assert write == b"\x90\x06", write.hex()
        commit_gi_us = interrogate(peer, ca, True, 12.5)
        select_execute(peer, 11, False)
        confirm(peer, request(peer, 13, -25.0, True), False)
        select_execute(peer, 11, True)
        select_execute(peer, 13, -25.0)
        confirm(peer, request(peer, 12, 7.5, True), True)
        peer.set_started(False)
        peer.set_started(True)
        confirm(peer, request(peer, 12, 7.5, False), False)

    wait("iec104_revoke")
    with connect() as sock:
        peer = Peer(sock)
        peer.set_started(True)
        confirm(peer, request(peer, 12, 8.0, True), True)
        request(peer, 12, 8.0, False)
        # Ordered after the I frame on the same stream, so revoke sees the admitted intent.
        peer.set_started(False)

    wait("iec104_revoked")
    with connect() as sock:
        peer = Peer(sock)
        peer.set_started(True)
        confirm(peer, request(peer, 12, 8.0, False), False)
        reconnect_gi_us = interrogate(peer, ca, True, -10.0)

    return {"requests": count, "committed": 4, "retired": 1, "modbus_readback_kw": 12.5,
            "modbus_busy": True, "commit_gi_us": commit_gi_us, "reconnect_gi_us": reconnect_gi_us}

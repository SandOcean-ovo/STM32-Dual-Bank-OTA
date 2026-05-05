import argparse
import sys
import time


DEFAULT_INTERFACE = "pcan"
DEFAULT_CHANNEL = "PCAN_USBBUS1"
DEFAULT_BITRATE = 500000
DEFAULT_REQUEST_ID = 0x7E0
DEFAULT_RESPONSE_ID = 0x7E8
APP_SELFTEST_REQ_ID = 0x7EB
APP_SELFTEST_ACK_ID = 0x7EC
APP_SELFTEST_TAG = b"APP"
APP_SELFTEST_REQ_BYTE3 = ord("R")
APP_SELFTEST_ACK_BYTE3 = ord("K")
APP_SELFTEST_DONE_BYTE3 = ord("D")
APP_SELFTEST_FAIL_BYTE3 = ord("F")
APP_SELFTEST_BOOT_BYTE3 = ord("B")
SECURITY_KEY_MASK = 0xA5A5A5A5
TRANSFER_DATA_PAYLOAD_MAX = 62
APP_SLOT_A_ADDR = 0x08004000
APP_SLOT_B_ADDR = 0x08011800
APP_SLOT_SIZE = 0x0000D800
ROUTINES = {
    "erase-inactive": 0xFF00,
    "verify-inactive-crc": 0xFF01,
    "boot-info": 0xFF02,
}
SLOT_NAMES = {
    0: "A",
    1: "B",
}
STATE_NAMES = {
    0: "IDLE",
    1: "PENDING",
    2: "CONFIRMED",
    3: "TESTRUN",
}


def parse_int(value):
    return int(value, 0)


def parse_hex_byte(value):
    number = int(value, 16) if not value.lower().startswith("0x") else int(value, 0)
    if number < 0 or number > 0xFF:
        raise argparse.ArgumentTypeError(f"{value} is outside byte range")
    return number


def frame_to_hex(data):
    if data is None:
        return "NO RESPONSE"
    return " ".join(f"{byte:02X}" for byte in data)


def describe_response(data):
    if not data:
        return "NO RESPONSE"
    if len(data) >= 3 and data[0] == 0x7F:
        return f"NEGATIVE sid=0x{data[1]:02X} nrc=0x{data[2]:02X}"
    return f"POSITIVE sid=0x{data[0]:02X}"


def calculate_key(seed):
    return (((seed << 3) & 0xFFFFFFFF) | (seed >> 29)) ^ SECURITY_KEY_MASK


def stm32_crc32(data):
    padding = (4 - len(data) % 4) % 4
    data += b"\xFF" * padding

    crc = 0xFFFFFFFF
    for offset in range(0, len(data), 4):
        word = int.from_bytes(data[offset:offset + 4], "little")
        crc ^= word
        for _ in range(32):
            if crc & 0x80000000:
                crc = (crc << 1) ^ 0x04C11DB7
            else:
                crc <<= 1
            crc &= 0xFFFFFFFF

    return crc


def read_firmware(path):
    with open(path, "rb") as firmware_file:
        data = firmware_file.read()

    padding = (4 - len(data) % 4) % 4
    if padding:
        data += b"\xFF" * padding

    return data


def slot_name(slot):
    return SLOT_NAMES.get(slot, f"?{slot}")


def slot_addr_to_index(address):
    if address == APP_SLOT_A_ADDR:
        return 0
    if address == APP_SLOT_B_ADDR:
        return 1
    return None


def infer_firmware_slot(path, firmware):
    if len(firmware) >= 8:
        reset_vector = int.from_bytes(firmware[4:8], "little") & 0xFFFFFFFE
        if APP_SLOT_A_ADDR <= reset_vector < (APP_SLOT_A_ADDR + APP_SLOT_SIZE):
            return 0
        if APP_SLOT_B_ADDR <= reset_vector < (APP_SLOT_B_ADDR + APP_SLOT_SIZE):
            return 1

    name = path.replace("\\", "/").split("/")[-1].lower()
    if "app_a" in name or "slot_a" in name:
        return 0
    if "app_b" in name or "slot_b" in name:
        return 1
    return None


def build_bus(args):
    try:
        import can
    except ImportError as exc:
        raise RuntimeError(
            "python-can is not installed. Install it with: python -m pip install python-can"
        ) from exc

    try:
        return can.Bus(interface=args.interface, channel=args.channel, bitrate=args.bitrate)
    except TypeError:
        return can.interface.Bus(interface=args.interface, channel=args.channel, bitrate=args.bitrate)


class CanUdsClient:
    def __init__(self, bus, request_id, response_id, timeout, pad, frame_log=False):
        self.bus = bus
        self.request_id = request_id
        self.response_id = response_id
        self.timeout = timeout
        self.pad = pad
        self.frame_log = frame_log

    def _build_message(self, frame):
        try:
            import can
        except ImportError as exc:
            raise RuntimeError(
                "python-can is not installed. Install it with: python -m pip install python-can"
            ) from exc

        data = bytes(frame)
        if len(data) == 0 or len(data) > 8:
            raise ValueError("CAN frame data length must be 1..8 bytes")

        if self.pad:
            data = data + (b"\x00" * (8 - len(data)))

        return can.Message(arbitration_id=self.request_id, data=data, is_extended_id=False)

    def _send_frame(self, frame, timeout=None):
        message = self._build_message(frame)
        if self.frame_log:
            print(f"CAN TX id=0x{self.request_id:03X} data={frame_to_hex(message.data)}")
        self.bus.send(message, timeout=timeout)

    def _recv_frame(self, timeout=None):
        if timeout is None:
            timeout = self.timeout

        end_time = time.monotonic() + timeout
        while time.monotonic() < end_time:
            remaining = max(0.0, end_time - time.monotonic())
            response = self.bus.recv(remaining)
            if response is None:
                break
            if response.is_extended_id:
                continue
            if response.arbitration_id != self.response_id:
                continue

            data = bytes(response.data)
            return data

        return None

    def _send_isotp_payload(self, payload, timeout=None):
        payload = bytes(payload)
        if len(payload) == 0 or len(payload) > 0x0FFF:
            raise ValueError("UDS payload length must be 1..4095 bytes")

        if len(payload) <= 7:
            self._send_frame(bytes([len(payload)]) + payload, timeout=timeout)
            return

        first_frame = bytes([0x10 | (len(payload) >> 8), len(payload) & 0xFF]) + payload[:6]
        self._send_frame(first_frame, timeout=timeout)

        flow_control = self._recv_frame(timeout)
        if flow_control is None:
            raise TimeoutError("timeout waiting for ISO-TP FlowControl")
        if self.frame_log:
            print(f"CAN RX id=0x{self.response_id:03X} data={frame_to_hex(flow_control)}")
        if len(flow_control) < 3 or (flow_control[0] >> 4) != 0x3 or (flow_control[0] & 0x0F) != 0x0:
            raise RuntimeError(f"unexpected FlowControl: {frame_to_hex(flow_control)}")

        stmin = flow_control[2]
        offset = 6
        sn = 1
        while offset < len(payload):
            chunk = payload[offset:offset + 7]
            self._send_frame(bytes([0x20 | sn]) + chunk, timeout=timeout)
            offset += len(chunk)
            sn = (sn + 1) & 0x0F
            if stmin:
                time.sleep(stmin / 1000.0)

    def _recv_isotp_payload(self, timeout=None):
        frame = self._recv_frame(timeout)
        if frame is None:
            return None
        if self.frame_log:
            print(f"CAN RX id=0x{self.response_id:03X} data={frame_to_hex(frame)}")

        frame_type = frame[0] >> 4
        if frame_type == 0x0:
            length = frame[0] & 0x0F
            if length == 0 or length > 7 or (length + 1) > len(frame):
                raise RuntimeError(f"invalid SingleFrame: {frame_to_hex(frame)}")
            return frame[1:1 + length]

        if frame_type != 0x1:
            raise RuntimeError(f"unexpected ISO-TP frame: {frame_to_hex(frame)}")

        if len(frame) < 2:
            raise RuntimeError(f"invalid FirstFrame: {frame_to_hex(frame)}")

        length = ((frame[0] & 0x0F) << 8) | frame[1]
        data = bytearray(frame[2:])
        self._send_frame(bytes([0x30, 0x00, 0x00]), timeout=timeout)
        expected_sn = 1
        while len(data) < length:
            cf = self._recv_frame(timeout)
            if cf is None:
                raise TimeoutError("timeout waiting for ConsecutiveFrame")
            if self.frame_log:
                print(f"CAN RX id=0x{self.response_id:03X} data={frame_to_hex(cf)}")
            if len(cf) < 2 or (cf[0] >> 4) != 0x2:
                raise RuntimeError(f"unexpected ConsecutiveFrame: {frame_to_hex(cf)}")
            if (cf[0] & 0x0F) != expected_sn:
                raise RuntimeError(
                    f"wrong ConsecutiveFrame SN: expected {expected_sn:X}, got {cf[0] & 0x0F:X}"
                )
            data.extend(cf[1:])
            expected_sn = (expected_sn + 1) & 0x0F

        return bytes(data[:length])

    def request(self, payload, timeout=None, print_io=True):
        if timeout is None:
            timeout = self.timeout

        if print_io:
            print(f"UDS TX: {frame_to_hex(payload)}")
        self._send_isotp_payload(payload, timeout=timeout)
        response = self._recv_isotp_payload(timeout=timeout)

        if print_io:
            if response is None:
                print("UDS RX: timeout")
            else:
                print(f"UDS RX: {frame_to_hex(response)}")
                print(describe_response(response))
        return response


def expect_positive(response, expected_sid):
    return response is not None and len(response) > 0 and response[0] == expected_sid


def enter_programming(client):
    response = client.request(bytes([0x10, 0x02]))
    if not expect_positive(response, 0x50):
        return False
    return True


def unlock(client):
    response = client.request(bytes([0x27, 0x01]))
    if not expect_positive(response, 0x67) or len(response) < 6 or response[1] != 0x01:
        return False

    seed = int.from_bytes(response[2:6], "big")
    key = calculate_key(seed)
    print(f"SEED=0x{seed:08X} KEY=0x{key:08X}")
    response = client.request(bytes([0x27, 0x02]) + key.to_bytes(4, "big"))
    return expect_positive(response, 0x67) and len(response) >= 2 and response[1] == 0x02


def run_raw(client, args):
    response = client.request(bytes(args.bytes))
    return 0 if response is not None else 1


def run_session(client, args):
    response = client.request(bytes([0x10, args.session_type]))
    return 0 if expect_positive(response, 0x50) else 1


def run_unlock(client, args):
    if not enter_programming(client):
        return 1
    return 0 if unlock(client) else 1


def run_smoke(client, args):
    print("Step 1: enter programming session")
    if not enter_programming(client):
        return 1

    print("Step 2: security seed/key")
    if not unlock(client):
        return 1

    print("TEST PASS: CAN smoke")
    return 0


def run_erase_inactive(client, args):
    if not enter_programming(client):
        return 1
    if not unlock(client):
        return 1

    response = client.request(bytes([0x31, 0x01, 0xFF, 0x00]), timeout=args.routine_timeout)
    return 0 if expect_positive(response, 0x71) else 1


def run_reset(client, args):
    response = client.request(bytes([0x11, args.reset_type]))
    return 0 if expect_positive(response, 0x51) else 1


def decode_boot_info_response(response):
    if not expect_positive(response, 0x71) or len(response) < 26:
        return None
    if response[1] != 0x01 or int.from_bytes(response[2:4], "big") != ROUTINES["boot-info"]:
        return None

    return {
        "valid": response[4],
        "state": response[5],
        "active_slot": response[6],
        "candidate_slot": response[7],
        "boot_attempts": response[8],
        "max_boot_attempts": response[9],
        "firmware_size": int.from_bytes(response[10:14], "big"),
        "crc": int.from_bytes(response[14:18], "big"),
        "inactive_addr": int.from_bytes(response[18:22], "big"),
        "sequence": int.from_bytes(response[22:26], "big"),
    }


def print_boot_info(info):
    inactive_slot = slot_addr_to_index(info["inactive_addr"])
    state_text = STATE_NAMES.get(info["state"], f"?{info['state']}")
    print(
        "BOOT_INFO: "
        f"valid={info['valid']} "
        f"state={state_text} "
        f"active={slot_name(info['active_slot'])} "
        f"candidate={slot_name(info['candidate_slot'])} "
        f"attempts={info['boot_attempts']}/{info['max_boot_attempts']} "
        f"size={info['firmware_size']} "
        f"crc=0x{info['crc']:08X} "
        f"inactive={slot_name(inactive_slot)}(0x{info['inactive_addr']:08X}) "
        f"sequence={info['sequence']}"
    )


def request_boot_info(client, args):
    routine_id = ROUTINES["boot-info"]
    response = client.request(bytes([0x31, 0x01]) + routine_id.to_bytes(2, "big"), timeout=args.routine_timeout)
    info = decode_boot_info_response(response)
    if info is None:
        print("BOOT_INFO: unsupported or invalid response")
        return None
    print_boot_info(info)
    return info


def request_erase_inactive(client, args):
    routine_id = ROUTINES["erase-inactive"]
    response = client.request(bytes([0x31, 0x01]) + routine_id.to_bytes(2, "big"), timeout=args.erase_timeout)
    return expect_positive(response, 0x71)


def request_download(client, args, address, size):
    request = bytes([0x34, 0x00, 0x44]) + address.to_bytes(4, "big") + size.to_bytes(4, "big")
    response = client.request(request)
    return expect_positive(response, 0x74)


def transfer_firmware(client, args, firmware):
    block = 1
    total = len(firmware)
    start_time = time.monotonic()

    for offset in range(0, total, TRANSFER_DATA_PAYLOAD_MAX):
        chunk = firmware[offset:offset + TRANSFER_DATA_PAYLOAD_MAX]
        response = client.request(bytes([0x36, block]) + chunk, timeout=args.transfer_timeout, print_io=args.verbose)
        if not expect_positive(response, 0x76) or len(response) < 2 or response[1] != block:
            print(f"TRANSFER FAIL: block=0x{block:02X} offset={offset}")
            return False

        if (offset == 0) or ((offset + len(chunk)) >= total) or ((block % args.progress_every) == 0):
            percent = ((offset + len(chunk)) * 100) // total
            elapsed = time.monotonic() - start_time
            print(f"TRANSFER: {offset + len(chunk)}/{total} bytes {percent}% block=0x{block:02X} elapsed={elapsed:.1f}s")

        block = (block + 1) & 0xFF

    return True


def request_transfer_exit(client, args, size, crc):
    request = bytes([0x37]) + size.to_bytes(4, "big") + crc.to_bytes(4, "big")
    response = client.request(request, timeout=args.routine_timeout)
    return expect_positive(response, 0x77)


def listen_app_selftest_can(bus, listen_timeout, confirm_timeout, frame_log=False):
    try:
        import can
    except ImportError as exc:
        raise RuntimeError(
            "python-can is not installed. Install it with: python -m pip install python-can"
        ) from exc

    print(f"LISTEN_CAN: id=0x{APP_SELFTEST_REQ_ID:03X} {listen_timeout:.1f}s")
    deadline = time.monotonic() + listen_timeout
    ack_sent = False
    confirm_deadline = None
    ack_slot = None

    while True:
        now = time.monotonic()
        if not ack_sent:
            remaining = deadline - now
        else:
            remaining = confirm_deadline - now
        if remaining <= 0:
            break

        message = bus.recv(min(remaining, 0.2))
        if message is None:
            continue
        if message.is_extended_id:
            continue
        if message.arbitration_id != APP_SELFTEST_REQ_ID:
            continue
        if frame_log:
            print(f"CAN RX id=0x{message.arbitration_id:03X} data={frame_to_hex(message.data)}")

        data = bytes(message.data)
        if len(data) < 5 or not data.startswith(APP_SELFTEST_TAG):
            continue
        tag3 = data[3]
        slot_idx = data[4]

        if (not ack_sent) and tag3 == APP_SELFTEST_REQ_BYTE3:
            print(f"APP_SELFTEST_REQ: slot={slot_name(slot_idx)}")
            ack_payload = APP_SELFTEST_TAG + bytes([APP_SELFTEST_ACK_BYTE3, slot_idx])
            ack = can.Message(
                arbitration_id=APP_SELFTEST_ACK_ID,
                data=ack_payload,
                is_extended_id=False,
            )
            bus.send(ack)
            if frame_log:
                print(f"CAN TX id=0x{APP_SELFTEST_ACK_ID:03X} data={frame_to_hex(ack.data)}")
            print(f"APP_SELFTEST_ACK: slot={slot_name(slot_idx)}")
            ack_sent = True
            ack_slot = slot_idx
            confirm_deadline = time.monotonic() + confirm_timeout
            continue

        if ack_sent and tag3 == APP_SELFTEST_REQ_BYTE3:
            continue

        if ack_sent and tag3 == APP_SELFTEST_DONE_BYTE3 and slot_idx == ack_slot:
            print(f"APP_SELFTEST_DONE: slot={slot_name(slot_idx)}")
            return True

        if ack_sent and tag3 == APP_SELFTEST_FAIL_BYTE3 and slot_idx == ack_slot:
            print(f"APP_SELFTEST_FAIL: slot={slot_name(slot_idx)} (metadata write failed on APP)")
            return False

    if not ack_sent:
        print("NO SELFTEST_REQ RECEIVED")
        return False

    print("ACK SENT BUT NO DONE/FAIL RECEIVED")
    return False


def confirm_after_reset_can(bus, args):
    return listen_app_selftest_can(
        bus,
        listen_timeout=args.listen_timeout,
        confirm_timeout=args.confirm_timeout,
        frame_log=args.frame_log,
    )


def test_pass(name, detail):
    print(f"TEST PASS [{name}]: {detail}")
    return 0


def test_fail(name, reason, response=None, expected=None):
    print(f"TEST FAIL [{name}]: {reason}")
    if expected is not None:
        print(f"  expected: {expected}")
    if response is not None:
        print(f"  got: {frame_to_hex(response)}")
    return 1


def is_negative(response, sid, nrc):
    return response is not None and len(response) >= 3 and response[0] == 0x7F and response[1] == sid and response[2] == nrc


def wait_rollback_via_can(bus, timeout, candidate_slot, frame_log=False):
    deadline = time.monotonic() + timeout
    timeout_count = 0
    last_boot_slot = None

    print(f"WAIT_ROLLBACK_CAN: {timeout:.1f}s (observing 0x{APP_SELFTEST_REQ_ID:03X})")
    while time.monotonic() < deadline:
        message = bus.recv(0.2)
        if message is None:
            continue
        if message.is_extended_id or message.arbitration_id != APP_SELFTEST_REQ_ID:
            continue
        data = bytes(message.data)
        if len(data) < 5 or not data.startswith(APP_SELFTEST_TAG):
            continue
        if frame_log:
            print(f"CAN RX id=0x{message.arbitration_id:03X} data={frame_to_hex(data)}")

        tag3 = data[3]
        slot_idx = data[4]

        if tag3 == APP_SELFTEST_BOOT_BYTE3:
            last_boot_slot = slot_idx
            print(f"APP_BOOT: slot={slot_name(slot_idx)}")
            if slot_idx != candidate_slot:
                return True, timeout_count, slot_idx
            continue

        if tag3 == APP_SELFTEST_REQ_BYTE3:
            timeout_count += 1
            print(f"APP_SELFTEST_REQ #{timeout_count}: slot={slot_name(slot_idx)}")
            continue

        if tag3 == APP_SELFTEST_DONE_BYTE3:
            print(f"UNEXPECTED APP_SELFTEST_DONE: slot={slot_name(slot_idx)}")
            return False, timeout_count, slot_idx

    return False, timeout_count, last_boot_slot


def run_fault_flow(client, args):
    firmware = read_firmware(args.file)
    firmware_size = len(firmware)
    firmware_crc = stm32_crc32(firmware)
    firmware_slot = infer_firmware_slot(args.file, firmware)

    print(f"FAULT: {args.name}")
    print(f"FILE: {args.file}")
    print(f"SIZE: {firmware_size} bytes")
    print(f"CRC: 0x{firmware_crc:08X}")
    if firmware_slot is not None:
        print(f"FIRMWARE_SLOT: {slot_name(firmware_slot)}")

    if args.name == "security-denied":
        if not enter_programming(client):
            return test_fail(args.name, "failed to enter programming session")

        seed_resp = client.request(bytes([0x27, 0x01]))
        if not expect_positive(seed_resp, 0x67) or len(seed_resp) < 6 or seed_resp[1] != 0x01:
            return test_fail(args.name, "failed to request seed", response=seed_resp, expected="67 01 <seed>")

        target_addr = args.address if args.address != 0 else APP_SLOT_B_ADDR
        request = bytes([0x34, 0x00, 0x44]) + target_addr.to_bytes(4, "big") + firmware_size.to_bytes(4, "big")
        response = client.request(request)
        if is_negative(response, 0x34, 0x33):
            return test_pass(
                args.name,
                "RequestDownload rejected with NRC 0x33 when key was not sent",
            )
        return test_fail(
            args.name,
            "RequestDownload was not rejected by security access",
            response=response,
            expected="7F 34 33",
        )

    if not enter_programming(client):
        return test_fail(args.name, "failed to enter programming session")
    if not unlock(client):
        return test_fail(args.name, "failed to unlock security access")

    boot_info = request_boot_info(client, args)
    if boot_info is None:
        return test_fail(args.name, "failed to read boot-info before fault injection")

    target_addr = args.address if args.address != 0 else boot_info["inactive_addr"]
    target_slot = slot_addr_to_index(target_addr)
    if target_slot is None:
        return test_fail(args.name, f"invalid target address 0x{target_addr:08X}")

    if args.name == "out-of-range":
        invalid_size = APP_SLOT_SIZE + 4
        request = bytes([0x34, 0x00, 0x44]) + target_addr.to_bytes(4, "big") + invalid_size.to_bytes(4, "big")
        response = client.request(request)
        if is_negative(response, 0x34, 0x31):
            return test_pass(
                args.name,
                f"RequestDownload size 0x{invalid_size:X} rejected with NRC 0x31",
            )
        return test_fail(
            args.name,
            "out-of-range download was not rejected",
            response=response,
            expected="7F 34 31",
        )

    if not args.no_erase:
        if not request_erase_inactive(client, args):
            return test_fail(args.name, "erase-inactive routine did not return positive")

    if not request_download(client, args, target_addr, firmware_size):
        return test_fail(
            args.name,
            "RequestDownload rejected before fault injection",
            expected="positive response 74",
        )

    if args.name == "incomplete-transfer":
        chunk = firmware[:TRANSFER_DATA_PAYLOAD_MAX]
        response = client.request(bytes([0x36, 0x01]) + chunk, timeout=args.transfer_timeout)
        if not expect_positive(response, 0x76):
            return test_fail(
                args.name,
                "first TransferData block was not accepted",
                response=response,
                expected="positive response 76 01",
            )
        print("STOP: transfer intentionally left incomplete")
        return test_pass(
            args.name,
            "first block accepted, transfer intentionally stopped before metadata can be marked pending",
        )

    if args.name == "wrong-block":
        chunk = firmware[:TRANSFER_DATA_PAYLOAD_MAX]
        response = client.request(bytes([0x36, 0x02]) + chunk, timeout=args.transfer_timeout)
        if is_negative(response, 0x36, 0x73):
            return test_pass(
                args.name,
                "bootloader rejected wrong block sequence with NRC 0x73",
            )
        return test_fail(
            args.name,
            "wrong block sequence was not rejected",
            response=response,
            expected="7F 36 73",
        )

    if not transfer_firmware(client, args, firmware):
        return test_fail(args.name, "normal transfer failed before injected fault")

    if args.name == "bad-crc":
        bad_crc = firmware_crc ^ 0x00000001
        request = bytes([0x37]) + firmware_size.to_bytes(4, "big") + bad_crc.to_bytes(4, "big")
        response = client.request(request, timeout=args.routine_timeout)
        if is_negative(response, 0x37, 0x72):
            return test_pass(
                args.name,
                "bootloader rejected mismatched CRC with NRC 0x72",
            )
        return test_fail(
            args.name,
            "bad CRC was not rejected",
            response=response,
            expected="7F 37 72",
        )

    if args.name == "no-confirm":
        if not request_transfer_exit(client, args, firmware_size, firmware_crc):
            return test_fail(args.name, "valid transfer did not finish before no-confirm test")

        print("RESET: ECUReset 0x03")
        reset_response = client.request(bytes([0x11, 0x03]))
        if not expect_positive(reset_response, 0x51):
            return test_fail(args.name, "ECUReset was rejected", response=reset_response, expected="51 03")

        observed, timeout_count, boot_slot = wait_rollback_via_can(
            client.bus,
            timeout=args.listen_timeout,
            candidate_slot=target_slot,
            frame_log=args.frame_log,
        )
        if not observed:
            return test_fail(
                args.name,
                f"did not observe rollback BOOT frame on CAN within {args.listen_timeout:.0f}s "
                f"(REQ count={timeout_count}, last BOOT slot={slot_name(boot_slot) if boot_slot is not None else 'none'})",
            )

        return test_pass(
            args.name,
            f"APP issued {timeout_count} selftest REQ(s) without ACK; "
            f"rollback observed: APP rebooted on slot={slot_name(boot_slot)} (candidate was {slot_name(target_slot)})",
        )

    print(f"unsupported fault flow: {args.name}", file=sys.stderr)
    return 2


def run_boot_info(client, args):
    if not enter_programming(client):
        return 1
    if not unlock(client):
        return 1
    if request_boot_info(client, args) is None:
        return 1

    if args.exit:
        print("EXIT: default session")
        response = client.request(bytes([0x10, 0x01]))
        if not expect_positive(response, 0x50):
            return 1

    return 0


def run_program_inactive(client, args):
    firmware = read_firmware(args.file)
    firmware_size = len(firmware)
    firmware_crc = stm32_crc32(firmware)
    firmware_slot = infer_firmware_slot(args.file, firmware)

    print(f"FILE: {args.file}")
    print(f"SIZE: {firmware_size} bytes")
    print(f"CRC: 0x{firmware_crc:08X}")
    if firmware_slot is not None:
        print(f"FIRMWARE_SLOT: {slot_name(firmware_slot)}")
    else:
        print("FIRMWARE_SLOT: unknown")

    if not enter_programming(client):
        return 1
    if not unlock(client):
        return 1

    boot_info = request_boot_info(client, args)
    if boot_info is None:
        return 1

    target_addr = args.address if args.address != 0 else boot_info["inactive_addr"]
    target_slot = slot_addr_to_index(target_addr)
    if target_slot is None:
        print(f"TARGET_SLOT: invalid address 0x{target_addr:08X}")
        return 1
    if firmware_slot is not None and firmware_slot != target_slot:
        print(f"FIRMWARE_SLOT_MISMATCH: firmware={slot_name(firmware_slot)} target={slot_name(target_slot)}")
        return 1

    print(f"TARGET: slot={slot_name(target_slot)} addr=0x{target_addr:08X}")

    print("ERASE: inactive slot")
    if not request_erase_inactive(client, args):
        return 1

    print("DOWNLOAD: request")
    if not request_download(client, args, target_addr, firmware_size):
        return 1

    print("TRANSFER: data")
    if not transfer_firmware(client, args, firmware):
        return 1

    print("TRANSFER_EXIT: CRC check and pending metadata")
    if not request_transfer_exit(client, args, firmware_size, firmware_crc):
        return 1

    print("VERIFY: pending metadata")
    verify_info = request_boot_info(client, args)
    if verify_info is None:
        return 1
    if verify_info["state"] != 1 or verify_info["candidate_slot"] != target_slot:
        print("PENDING_VERIFY_FAIL: metadata did not enter PENDING for target slot")
        return 1
    if verify_info["firmware_size"] != firmware_size or verify_info["crc"] != firmware_crc:
        print("PENDING_VERIFY_FAIL: metadata size/crc mismatch")
        return 1

    did_reset = False
    if args.reset or args.confirm:
        print("RESET: ECUReset 0x03")
        reset_response = client.request(bytes([0x11, 0x03]))
        if not expect_positive(reset_response, 0x51):
            return 1
        did_reset = True

    if args.confirm:
        print("CONFIRM: listening on CAN for APP selftest request")
        if not confirm_after_reset_can(client.bus, args):
            return 1
        print("TEST PASS: CAN program-inactive confirmed")
        return 0

    if did_reset:
        print("PROGRAM PASS: CAN program-inactive pending metadata verified and reset sent")
        print("NOTE: pass --confirm to ACK the APP selftest request over CAN; otherwise rollback is expected.")
    else:
        print("PROGRAM PASS: CAN program-inactive pending metadata verified")
    return 0


def add_common_args(parser, default=argparse.SUPPRESS):
    parser.add_argument("--interface", default=default,
                        help=f"python-can interface, default: {DEFAULT_INTERFACE}")
    parser.add_argument("--channel", default=default,
                        help=f"CAN channel, default: {DEFAULT_CHANNEL}")
    parser.add_argument("--bitrate", type=parse_int, default=default,
                        help=f"CAN bitrate, default: {DEFAULT_BITRATE}")
    parser.add_argument("--request-id", type=parse_int, default=default,
                        help="Bootloader request standard ID, default: 0x7E0")
    parser.add_argument("--response-id", type=parse_int, default=default,
                        help="Bootloader response standard ID, default: 0x7E8")
    parser.add_argument("--timeout", type=float, default=default,
                        help="response timeout in seconds, default: 0.5")
    parser.add_argument("--pad", action="store_true", default=default,
                        help="pad CAN data field to 8 bytes with 0x00")
    parser.add_argument("--frame-log", action="store_true", default=default,
                        help="print raw CAN ISO-TP frames")


def build_parser():
    parser = argparse.ArgumentParser(
        description="UDS-over-simplified-ISO-TP test tool for the bootloader CAN transport."
    )
    add_common_args(parser)

    subparsers = parser.add_subparsers(dest="command", required=True)

    raw = subparsers.add_parser("raw", help="send UDS payload bytes; ISO-TP is added by this script")
    add_common_args(raw)
    raw.add_argument("bytes", nargs="+", type=parse_hex_byte,
                     help="payload bytes, example: 10 02")
    raw.set_defaults(func=run_raw)

    session = subparsers.add_parser("session", help="send DiagnosticSessionControl")
    add_common_args(session)
    session.add_argument("session_type", type=parse_int, nargs="?", default=0x02,
                         help="session type, default: 0x02 programming")
    session.set_defaults(func=run_session)

    unlock_cmd = subparsers.add_parser("unlock", help="enter programming and run seed/key")
    add_common_args(unlock_cmd)
    unlock_cmd.set_defaults(func=run_unlock)

    smoke = subparsers.add_parser("smoke", help="10 02 + 27 seed/key smoke test")
    add_common_args(smoke)
    smoke.set_defaults(func=run_smoke)

    erase = subparsers.add_parser("erase-inactive", help="unlock then run routine 31 01 FF 00")
    add_common_args(erase)
    erase.add_argument("--routine-timeout", type=float, default=8.0,
                       help="erase response timeout in seconds, default: 8")
    erase.set_defaults(func=run_erase_inactive)

    boot_info = subparsers.add_parser("boot-info", help="unlock then read boot metadata")
    add_common_args(boot_info)
    boot_info.add_argument("--routine-timeout", type=float, default=2.0,
                           help="routine response timeout in seconds, default: 2")
    boot_info.add_argument("--exit", action="store_true",
                           help="return to default session after printing boot-info")
    boot_info.set_defaults(func=run_boot_info)

    program = subparsers.add_parser("program-inactive", help="download firmware to inactive slot over CAN ISO-TP")
    add_common_args(program)
    program.add_argument("file", help="firmware .bin linked for the inactive slot")
    program.add_argument("--address", type=parse_int, default=0,
                         help="target address; 0 uses boot-info inactive address")
    program.add_argument("--erase-timeout", type=float, default=12.0,
                         help="erase response timeout in seconds, default: 12")
    program.add_argument("--routine-timeout", type=float, default=4.0,
                         help="routine response timeout in seconds, default: 4")
    program.add_argument("--transfer-timeout", type=float, default=1.0,
                         help="transfer block response timeout in seconds, default: 1")
    program.add_argument("--progress-every", type=int, default=32,
                         help="print progress every N transfer blocks, default: 32")
    program.add_argument("--reset", action="store_true",
                         help="send ECUReset after transfer exit")
    program.add_argument("--confirm", action="store_true",
                         help="after reset, listen on CAN for APP selftest request and ACK it (implies --reset)")
    program.add_argument("--listen-timeout", type=float, default=20.0,
                         help="seconds to wait for APP selftest request on CAN, default: 20")
    program.add_argument("--confirm-timeout", type=float, default=8.0,
                         help="seconds to wait for APP_SELFTEST_DONE/FAIL after the ACK, default: 8")
    program.add_argument("--verbose", action="store_true",
                         help="print every TransferData UDS request/response")
    program.set_defaults(func=run_program_inactive)

    reset = subparsers.add_parser("reset", help="send ECUReset")
    add_common_args(reset)
    reset.add_argument("reset_type", type=parse_int, nargs="?", default=0x03,
                       help="reset type, default: 0x03 soft")
    reset.set_defaults(func=run_reset)

    fault = subparsers.add_parser(
        "fault",
        help="run negative test flows over CAN (week 2 rollback validation, CAN-only)",
    )
    add_common_args(fault)
    fault.add_argument(
        "name",
        choices=["incomplete-transfer", "wrong-block", "bad-crc", "no-confirm", "security-denied", "out-of-range"],
        help="fault case name",
    )
    fault.add_argument("file", help="firmware .bin used as the fault payload (must be linked for the inactive slot)")
    fault.add_argument("--address", type=parse_int, default=0,
                       help="target address; 0 uses boot-info inactive address")
    fault.add_argument("--no-erase", action="store_true",
                       help="skip erase before the fault flow")
    fault.add_argument("--erase-timeout", type=float, default=12.0,
                       help="erase response timeout in seconds, default: 12")
    fault.add_argument("--routine-timeout", type=float, default=4.0,
                       help="routine response timeout in seconds, default: 4")
    fault.add_argument("--transfer-timeout", type=float, default=1.0,
                       help="transfer block response timeout in seconds, default: 1")
    fault.add_argument("--progress-every", type=int, default=32,
                       help="print progress every N transfer blocks, default: 32")
    fault.add_argument("--listen-timeout", type=float, default=80.0,
                       help="seconds to observe CAN for rollback in no-confirm flow, default: 80")
    fault.add_argument("--verbose", action="store_true",
                       help="print every TransferData UDS request/response")
    fault.set_defaults(func=run_fault_flow)

    return parser


def main(argv=None):
    parser = build_parser()
    args = parser.parse_args(argv)
    args.interface = getattr(args, "interface", DEFAULT_INTERFACE)
    args.channel = getattr(args, "channel", DEFAULT_CHANNEL)
    args.bitrate = getattr(args, "bitrate", DEFAULT_BITRATE)
    args.request_id = getattr(args, "request_id", DEFAULT_REQUEST_ID)
    args.response_id = getattr(args, "response_id", DEFAULT_RESPONSE_ID)
    args.timeout = getattr(args, "timeout", 0.5)
    args.pad = getattr(args, "pad", False)
    args.frame_log = getattr(args, "frame_log", False)

    try:
        with build_bus(args) as bus:
            client = CanUdsClient(
                bus=bus,
                request_id=args.request_id,
                response_id=args.response_id,
                timeout=args.timeout,
                pad=args.pad,
                frame_log=args.frame_log,
            )
            return args.func(client, args)
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())

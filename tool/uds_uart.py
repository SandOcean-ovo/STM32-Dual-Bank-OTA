import argparse
import re
import sys
import time


SESSION_TYPES = {
    "default": 0x01,
    "programming": 0x02,
    "extended": 0x03,
}

RESET_TYPES = {
    "hard": 0x01,
    "soft": 0x03,
}

SECURITY_KEY_MASK = 0xA5A5A5A5
ROUTINES = {
    "erase-inactive": 0xFF00,
    "verify-inactive-crc": 0xFF01,
    "boot-info": 0xFF02,
}
TRANSFER_DATA_PAYLOAD_MAX = 62
RESPONSE_IDLE_TIMEOUT = 0.02
APP_SELFTEST_REQUEST = b"APP_SELFTEST_REQ"
APP_SELFTEST_OK = b"APP_SELFTEST_OK\r\n"
APP_SELFTEST_TIMEOUT_TEXT = b"APP_SELFTEST_TIMEOUT"
APP_CONFIRMED_TEXT = b"APP_CONFIRMED"
DEFAULT_MAX_BOOT_ATTEMPTS = 2
APP_SLOT_A_ADDR = 0x08004000
APP_SLOT_B_ADDR = 0x08011800
APP_SLOT_SIZE = 0x0000D800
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


def parse_hex_byte(value):
    text = value.strip().lower()
    if text.startswith("0x"):
        text = text[2:]
    number = int(text, 16)
    if number < 0 or number > 0xFF:
        raise argparse.ArgumentTypeError(f"{value} is outside byte range")
    return number


def frame_to_hex(data, limit=None):
    if limit is not None and len(data) > limit:
        prefix = " ".join(f"{byte:02X}" for byte in data[:limit])
        return f"{prefix} ... ({len(data)} bytes)"

    return " ".join(f"{byte:02X}" for byte in data)


def describe_response(response):
    if not response:
        return "NO RESPONSE"

    if response[0] == 0x7F and len(response) >= 3:
        return f"NEGATIVE sid=0x{response[1]:02X} nrc=0x{response[2]:02X}"

    return f"POSITIVE sid=0x{response[0]:02X}"


def is_positive(response, expected_sid):
    return bool(response) and response[0] == expected_sid


def test_pass(name, detail):
    print(f"TEST PASS: {name} - {detail}")
    return 0


def test_fail(name, reason, response=None, expected=None):
    print(f"TEST FAIL: {name} - {reason}")
    if expected is not None:
        print(f"EXPECTED: {expected}")
    if response is not None:
        print(f"ACTUAL: {frame_to_hex(response)}")
        print(describe_response(response))
    return 1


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


def slot_name(slot):
    return SLOT_NAMES.get(slot, f"?{slot}")


def slot_addr_to_index(address):
    if address == APP_SLOT_A_ADDR:
        return 0
    if address == APP_SLOT_B_ADDR:
        return 1
    return None


def slot_index_to_addr(slot):
    if slot == 0:
        return APP_SLOT_A_ADDR
    if slot == 1:
        return APP_SLOT_B_ADDR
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


def read_firmware(path):
    with open(path, "rb") as firmware_file:
        data = firmware_file.read()

    padding = (4 - len(data) % 4) % 4
    if padding:
        data += b"\xFF" * padding

    return data


def read_response(ser, timeout):
    response = bytearray()

    ser.timeout = timeout
    first_byte = ser.read(1)
    if not first_byte:
        return bytes(response)

    response.extend(first_byte)
    ser.timeout = RESPONSE_IDLE_TIMEOUT
    while len(response) < 64:
        next_byte = ser.read(1)
        if not next_byte:
            break
        response.extend(next_byte)

    return bytes(response)


def build_request(args):
    if args.command == "session":
        return bytes([0x10, SESSION_TYPES[args.type]])

    if args.command == "reset":
        return bytes([0x11, RESET_TYPES[args.type]])

    if args.command == "security":
        if args.action == "seed":
            return bytes([0x27, 0x01])
        if args.action == "key":
            key = args.key
            return bytes([0x27, 0x02]) + key.to_bytes(4, "big")

    if args.command == "routine":
        routine_id = ROUTINES[args.name]
        request = bytes([0x31, 0x01]) + routine_id.to_bytes(2, "big")
        if args.name == "verify-inactive-crc":
            if args.size is None or args.crc is None:
                raise ValueError("verify-inactive-crc requires --size and --crc")
            request += args.size.to_bytes(4, "big") + args.crc.to_bytes(4, "big")
        return request

    if args.command == "download":
        firmware = read_firmware(args.file)
        return bytes([0x34, 0x00, 0x44]) + args.address.to_bytes(4, "big") + len(firmware).to_bytes(4, "big")

    if args.command == "raw":
        return bytes(args.bytes)

    raise ValueError(f"unsupported command: {args.command}")


def transact(port, baudrate, request, timeout, response_delay):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    try:
        with serial.Serial(port=port, baudrate=baudrate, timeout=timeout) as ser:
            ser.reset_input_buffer()
            ser.write(request)
            ser.flush()
            time.sleep(response_delay)
            return read_response(ser, timeout)
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def transact_open(ser, request, timeout, response_delay):
    ser.timeout = timeout
    ser.reset_input_buffer()
    ser.write(request)
    ser.flush()
    time.sleep(response_delay)
    return read_response(ser, timeout)


def run_unlock(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=args.timeout) as ser:
            request = bytes([0x27, 0x01])
            print(f"TX: {frame_to_hex(request)}")
            response = transact_open(ser, request, args.timeout, args.response_delay)
            print(f"RX: {frame_to_hex(response)}")
            print(describe_response(response))

            if not is_positive(response, 0x67) or len(response) < 6 or response[1] != 0x01:
                return 1

            seed = int.from_bytes(response[2:6], "big")
            key = calculate_key(seed)
            request = bytes([0x27, 0x02]) + key.to_bytes(4, "big")
            print(f"TX: {frame_to_hex(request)}")
            response = transact_open(ser, request, args.timeout, args.response_delay)
            print(f"RX: {frame_to_hex(response)}")
            print(describe_response(response))
            return 0 if is_positive(response, 0x67) else 1
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def send_and_print(ser, request, args, timeout=None, response_delay=None, tx_limit=None, quiet=False):
    if timeout is None:
        timeout = args.timeout
    if response_delay is None:
        response_delay = args.response_delay

    if not quiet:
        print(f"TX: {frame_to_hex(request, tx_limit)}")
    response = transact_open(ser, request, timeout, response_delay)
    if not quiet:
        print(f"RX: {frame_to_hex(response)}")
        print(describe_response(response))
    return response


def enter_programming_session(ser, args):
    response = send_and_print(ser, bytes([0x10, SESSION_TYPES["programming"]]), args)
    if not is_positive(response, 0x50):
        return False

    response = send_and_print(ser, bytes([0x27, 0x01]), args)
    if not is_positive(response, 0x67) or len(response) < 6 or response[1] != 0x01:
        return False

    seed = int.from_bytes(response[2:6], "big")
    key = calculate_key(seed)
    response = send_and_print(ser, bytes([0x27, 0x02]) + key.to_bytes(4, "big"), args)
    return is_positive(response, 0x67)


def decode_boot_info_response(response):
    if not is_positive(response, 0x71) or len(response) < 26:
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


def request_boot_info(ser, args):
    routine_id = ROUTINES["boot-info"]
    response = send_and_print(
        ser,
        bytes([0x31, 0x01]) + routine_id.to_bytes(2, "big"),
        args,
        timeout=args.routine_timeout,
    )
    info = decode_boot_info_response(response)
    if info is None:
        print("BOOT_INFO: unsupported or invalid response")
        return None

    print_boot_info(info)
    return info


def request_erase_inactive(ser, args):
    routine_id = ROUTINES["erase-inactive"]
    response = send_and_print(
        ser,
        bytes([0x31, 0x01]) + routine_id.to_bytes(2, "big"),
        args,
        timeout=args.routine_timeout,
    )
    return is_positive(response, 0x71)


def request_verify_inactive_crc(ser, args, firmware_size, firmware_crc):
    routine_id = ROUTINES["verify-inactive-crc"]
    request = (
        bytes([0x31, 0x01]) +
        routine_id.to_bytes(2, "big") +
        firmware_size.to_bytes(4, "big") +
        firmware_crc.to_bytes(4, "big")
    )
    response = send_and_print(ser, request, args, timeout=args.routine_timeout)
    return is_positive(response, 0x71)


def run_boot_info_flow(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=args.timeout) as ser:
            if not enter_programming_session(ser, args):
                return 1
            return 0 if request_boot_info(ser, args) is not None else 1
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def run_erase_flow(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=args.timeout) as ser:
            if not enter_programming_session(ser, args):
                return 1
            return 0 if request_erase_inactive(ser, args) else 1
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def run_program_flow(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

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

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=args.timeout) as ser:
            if not enter_programming_session(ser, args):
                return 1

            boot_info = request_boot_info(ser, args)
            if boot_info is None:
                return 1

            target_addr = args.address if args.address != 0 else boot_info["inactive_addr"]
            target_slot = slot_addr_to_index(target_addr)
            if target_slot is None:
                print(f"TARGET_SLOT: invalid address 0x{target_addr:08X}")
                return 1

            if target_addr != boot_info["inactive_addr"]:
                print(
                    "ADDRESS MISMATCH: "
                    f"bootloader only allows inactive slot at 0x{boot_info['inactive_addr']:08X}"
                )
                return 1

            print(f"TARGET_SLOT: {slot_name(target_slot)} (0x{target_addr:08X})")
            if (firmware_slot is not None) and (firmware_slot != target_slot) and not args.allow_slot_mismatch:
                print(
                    "SLOT MISMATCH: "
                    f"firmware is linked for slot {slot_name(firmware_slot)}, "
                    f"but bootloader inactive slot is {slot_name(target_slot)}. "
                    "Abort before erasing/programming."
                )
                return 1

            if not args.no_erase:
                if not request_erase_inactive(ser, args):
                    return 1

            request = bytes([0x34, 0x00, 0x44]) + args.address.to_bytes(4, "big") + firmware_size.to_bytes(4, "big")
            response = send_and_print(ser, request, args)
            if not is_positive(response, 0x74):
                return 1

            block = 1
            offset = 0
            next_progress = 0
            while offset < firmware_size:
                chunk = firmware[offset:offset + TRANSFER_DATA_PAYLOAD_MAX]
                request = bytes([0x36, block]) + chunk
                response = send_and_print(
                    ser,
                    request,
                    args,
                    timeout=args.transfer_timeout,
                    response_delay=0.0,
                    tx_limit=16,
                    quiet=not args.verbose_transfer,
                )
                if not is_positive(response, 0x76) or len(response) < 2 or response[1] != block:
                    print(f"FAILED BLOCK: {block}")
                    print(f"TX: {frame_to_hex(request, 16)}")
                    print(f"RX: {frame_to_hex(response)}")
                    print(describe_response(response))
                    return 1

                offset += len(chunk)
                if args.verbose_transfer or offset >= next_progress or offset == firmware_size:
                    print(f"PROGRESS: {offset}/{firmware_size}")
                    next_progress += 1024
                block = (block + 1) & 0xFF

            if args.verify_routine:
                if not request_verify_inactive_crc(ser, args, firmware_size, firmware_crc):
                    return 1
            else:
                request = bytes([0x37]) + firmware_size.to_bytes(4, "big") + firmware_crc.to_bytes(4, "big")
                response = send_and_print(ser, request, args, timeout=args.routine_timeout)
                if not is_positive(response, 0x77):
                    return 1

            if args.confirm_after_reset:
                response = send_and_print(ser, bytes([0x11, RESET_TYPES["soft"]]), args)
                if not is_positive(response, 0x51):
                    return 1
                ser.reset_input_buffer()
                return listen_cloud_selftest(ser, args.listen_timeout, args.confirm_timeout)

            return 0
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def run_fault_flow(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    firmware = read_firmware(args.file)
    firmware_size = len(firmware)
    firmware_crc = stm32_crc32(firmware)

    print(f"FAULT: {args.name}")
    print(f"FILE: {args.file}")
    print(f"SIZE: {firmware_size} bytes")
    print(f"CRC: 0x{firmware_crc:08X}")

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=args.timeout) as ser:
            if args.name == "security-denied":
                response = send_and_print(ser, bytes([0x10, SESSION_TYPES["programming"]]), args)
                if not is_positive(response, 0x50):
                    return test_fail(
                        args.name,
                        "failed to enter programming session before security-denied test",
                        response=response,
                        expected="positive response 50 02",
                    )

                response = send_and_print(ser, bytes([0x27, 0x01]), args)
                if not is_positive(response, 0x67) or len(response) < 6 or response[1] != 0x01:
                    return test_fail(
                        args.name,
                        "failed to request seed; cannot prove locked security state",
                        response=response,
                        expected="positive response 67 01 <seed>",
                    )

                request = bytes([0x34, 0x00, 0x44]) + (0).to_bytes(4, "big") + firmware_size.to_bytes(4, "big")
                response = send_and_print(ser, request, args)
                if response == bytes([0x7F, 0x34, 0x33]):
                    return test_pass(
                        args.name,
                        "RequestDownload was rejected with NRC 0x33 when seed was requested but key was not sent",
                    )
                return test_fail(
                    args.name,
                    "RequestDownload was not rejected by security access as expected",
                    response=response,
                    expected="7F 34 33",
                )

            if not enter_programming_session(ser, args):
                return test_fail(
                    args.name,
                    "failed to enter programming session or unlock security access",
                )

            if args.name == "out-of-range":
                invalid_size = APP_SLOT_SIZE + 4
                request = bytes([0x34, 0x00, 0x44]) + (0).to_bytes(4, "big") + invalid_size.to_bytes(4, "big")
                response = send_and_print(ser, request, args)
                if response == bytes([0x7F, 0x34, 0x31]):
                    return test_pass(
                        args.name,
                        f"RequestDownload size 0x{invalid_size:X} was rejected with NRC 0x31",
                    )
                return test_fail(
                    args.name,
                    "out-of-range download request was not rejected as expected",
                    response=response,
                    expected="7F 34 31",
                )

            if not args.no_erase:
                if not request_erase_inactive(ser, args):
                    return test_fail(
                        args.name,
                        "erase-inactive routine did not return a positive response; check session, unlock state, or flash erase failure",
                    )

            request = bytes([0x34, 0x00, 0x44]) + args.address.to_bytes(4, "big") + firmware_size.to_bytes(4, "big")
            response = send_and_print(ser, request, args)
            if not is_positive(response, 0x74):
                return test_fail(
                    args.name,
                    "RequestDownload was rejected; possible slot mismatch, size out of range, or inactive slot state issue",
                    response=response,
                    expected="positive response 74",
                )

            if args.name == "incomplete-transfer":
                chunk = firmware[:TRANSFER_DATA_PAYLOAD_MAX]
                response = send_and_print(ser, bytes([0x36, 0x01]) + chunk, args, timeout=args.transfer_timeout, response_delay=0.0)
                if not is_positive(response, 0x76):
                    return test_fail(
                        args.name,
                        "first TransferData block was not accepted; download state may not be active or flash write failed",
                        response=response,
                        expected="positive response 76 01",
                    )
                print("STOP: transfer intentionally left incomplete")
                return test_pass(
                    args.name,
                    "first block accepted, then transfer intentionally stopped before metadata can be marked pending",
                )

            if args.name == "wrong-block":
                chunk = firmware[:TRANSFER_DATA_PAYLOAD_MAX]
                response = send_and_print(ser, bytes([0x36, 0x02]) + chunk, args, timeout=args.transfer_timeout, response_delay=0.0)
                if response == bytes([0x7F, 0x36, 0x73]):
                    return test_pass(
                        args.name,
                        "bootloader rejected wrong block sequence with NRC 0x73",
                    )
                return test_fail(
                    args.name,
                    "wrong block sequence was not rejected as expected",
                    response=response,
                    expected="7F 36 73",
                )

            block = 1
            offset = 0
            while offset < firmware_size:
                chunk = firmware[offset:offset + TRANSFER_DATA_PAYLOAD_MAX]
                response = send_and_print(
                    ser,
                    bytes([0x36, block]) + chunk,
                    args,
                    timeout=args.transfer_timeout,
                    response_delay=0.0,
                    tx_limit=16,
                    quiet=not args.verbose_transfer,
                )
                if not is_positive(response, 0x76) or len(response) < 2 or response[1] != block:
                    print(f"FAILED BLOCK: {block}")
                    return test_fail(
                        args.name,
                        "normal transfer failed before the injected fault; check flash write, block timing, or serial reliability",
                        response=response,
                        expected=f"positive response 76 {block:02X}",
                    )
                offset += len(chunk)
                block = (block + 1) & 0xFF

            if args.name == "bad-crc":
                bad_crc = firmware_crc ^ 0x00000001
                request = bytes([0x37]) + firmware_size.to_bytes(4, "big") + bad_crc.to_bytes(4, "big")
                response = send_and_print(ser, request, args, timeout=args.routine_timeout)
                if response == bytes([0x7F, 0x37, 0x72]):
                    return test_pass(
                        args.name,
                        "bootloader rejected mismatched CRC with NRC 0x72",
                    )
                return test_fail(
                    args.name,
                    "bad CRC was not rejected as expected; CRC check or transfer-exit validation may be wrong",
                    response=response,
                    expected="7F 37 72",
                )

            if args.name == "no-confirm":
                request = bytes([0x37]) + firmware_size.to_bytes(4, "big") + firmware_crc.to_bytes(4, "big")
                response = send_and_print(ser, request, args, timeout=args.routine_timeout)
                if not is_positive(response, 0x77):
                    return test_fail(
                        args.name,
                        "valid transfer did not finish successfully before no-confirm test",
                        response=response,
                        expected="positive response 77",
                    )
                response = send_and_print(ser, bytes([0x11, RESET_TYPES["soft"]]), args)
                if not is_positive(response, 0x51):
                    return test_fail(
                        args.name,
                        "ECU reset was rejected, so APP self-test could not be observed",
                        response=response,
                        expected="positive response 51 03",
                    )
                ser.reset_input_buffer()
                if listen_without_cloud_ack(ser, args.listen_timeout) == 0:
                    return test_pass(
                        args.name,
                        "APP requested cloud self-test and timed out without confirmation, as expected",
                    )
                return test_fail(
                    args.name,
                    "APP did not report self-test timeout, or it confirmed unexpectedly; check TESTRUN metadata, APP UART output, and confirm logic",
                )

            print(f"unsupported fault flow: {args.name}", file=sys.stderr)
            return 2
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def listen_cloud_selftest(ser, listen_timeout, confirm_timeout):
    deadline = time.monotonic() + listen_timeout
    rx_buffer = bytearray()

    print(f"LISTEN: {listen_timeout:.1f}s")
    while time.monotonic() < deadline:
        data = ser.read(64)
        if data:
            rx_buffer.extend(data)
            text = data.decode("ascii", errors="replace").replace("\r", "\\r").replace("\n", "\\n")
            print(f"RX_TEXT: {text}")
            if APP_SELFTEST_REQUEST in rx_buffer:
                ser.write(APP_SELFTEST_OK)
                ser.flush()
                print("TX_TEXT: APP_SELFTEST_OK")
                rx_buffer.clear()
                deadline = time.monotonic() + confirm_timeout
        if b"APP_CONFIRMED" in rx_buffer:
            print("CONFIRMED")
            return 0
        if b"APP_SELFTEST_TIMEOUT" in rx_buffer:
            print("APP reported self-test timeout")
            return 1

    print("NO CONFIRMATION")
    return 1


def listen_without_cloud_ack(ser, listen_timeout):
    deadline = time.monotonic() + listen_timeout
    rx_buffer = bytearray()
    timeout_count = 0
    max_attempts = DEFAULT_MAX_BOOT_ATTEMPTS
    expected_active_slot = None
    post_timeout_deadline = None

    print(f"LISTEN_NO_ACK: {listen_timeout:.1f}s")
    while time.monotonic() < deadline:
        data = ser.read(64)
        if data:
            rx_buffer.extend(data)
            text = data.decode("ascii", errors="replace").replace("\r", "\\r").replace("\n", "\\n")
            print(f"RX_TEXT: {text}")

            decoded = rx_buffer.decode("ascii", errors="ignore")
            for match in re.finditer(
                r"APP_META state=(\d+) active=(\d+) candidate=(\d+) attempts=(\d+)/(\d+)",
                decoded,
            ):
                state = int(match.group(1))
                active_slot = int(match.group(2))
                candidate_slot = int(match.group(3))
                attempts = int(match.group(4))
                max_attempts = int(match.group(5))

                if state == 3:
                    expected_active_slot = active_slot
                elif state in (0, 2) and active_slot == candidate_slot:
                    if expected_active_slot is None or active_slot == expected_active_slot:
                        print(
                            "ROLLBACK_CONFIRMED: "
                            f"state={STATE_NAMES.get(state, state)} "
                            f"active={slot_name(active_slot)} "
                            f"candidate={slot_name(candidate_slot)} "
                            f"attempts={attempts}/{max_attempts}"
                        )
                        return 0

            observed_timeouts = rx_buffer.count(APP_SELFTEST_TIMEOUT_TEXT)
            if observed_timeouts > timeout_count:
                timeout_count = observed_timeouts
                print(f"APP reported self-test timeout ({timeout_count}/{max_attempts})")
                if timeout_count >= max_attempts and post_timeout_deadline is None:
                    post_timeout_deadline = time.monotonic() + 5.0

        if APP_CONFIRMED_TEXT in rx_buffer:
            print("unexpected APP_CONFIRMED")
            return 1

        if post_timeout_deadline is not None and time.monotonic() >= post_timeout_deadline:
            print("NO ROLLBACK CONFIRMATION")
            return 1

    if timeout_count == 0:
        print("NO TIMEOUT OBSERVED")
    else:
        print("NO ROLLBACK CONFIRMATION")
    return 1


def run_cloud_selftest(args):
    try:
        import serial
    except ImportError as exc:
        raise RuntimeError("pyserial is not installed. Install it with: pip install pyserial") from exc

    try:
        with serial.Serial(port=args.port, baudrate=args.baudrate, timeout=0.1) as ser:
            return listen_cloud_selftest(ser, args.listen_timeout, args.confirm_timeout)
    except serial.SerialException as exc:
        raise RuntimeError(str(exc)) from exc


def main():
    parser = argparse.ArgumentParser(description="Minimal UART UDS client for the STM32 bootloader.")
    parser.add_argument("--port", default="COM9", help="Serial port, for example COM9.")
    parser.add_argument("--baudrate", type=int, default=115200, help="UART baudrate.")
    parser.add_argument("--timeout", type=float, default=1.0, help="Response timeout in seconds.")
    parser.add_argument("--routine-timeout", type=float, default=5.0, help="Routine response timeout in seconds.")
    parser.add_argument("--transfer-timeout", type=float, default=1.0, help="TransferData response timeout in seconds.")
    parser.add_argument("--response-delay", type=float, default=0.05, help="Delay before reading response.")

    subparsers = parser.add_subparsers(dest="command", required=True)

    session_parser = subparsers.add_parser("session", help="Send 0x10 DiagnosticSessionControl.")
    session_parser.add_argument("type", choices=SESSION_TYPES.keys(), help="Diagnostic session type.")

    reset_parser = subparsers.add_parser("reset", help="Send 0x11 ECUReset.")
    reset_parser.add_argument("type", choices=RESET_TYPES.keys(), help="Reset type.")

    raw_parser = subparsers.add_parser("raw", help="Send raw request bytes, e.g. raw 10 02.")
    raw_parser.add_argument("bytes", nargs="+", type=parse_hex_byte, help="Hex bytes.")

    security_parser = subparsers.add_parser("security", help="Send 0x27 SecurityAccess.")
    security_subparsers = security_parser.add_subparsers(dest="action", required=True)
    security_subparsers.add_parser("seed", help="Request seed with 27 01.")
    security_subparsers.add_parser("unlock", help="Request seed and send calculated key.")
    key_parser = security_subparsers.add_parser("key", help="Send key with 27 02.")
    key_parser.add_argument("key", type=lambda value: int(value, 0), help="Key value, e.g. 0x36571665.")

    routine_parser = subparsers.add_parser("routine", help="Send 0x31 RoutineControl.")
    routine_parser.add_argument("name", choices=ROUTINES.keys(), help="Routine name.")
    routine_parser.add_argument("--size", type=lambda value: int(value, 0), help="Firmware size for verify-inactive-crc.")
    routine_parser.add_argument("--crc", type=lambda value: int(value, 0), help="Expected CRC for verify-inactive-crc.")

    download_parser = subparsers.add_parser("download", help="Send 0x34 RequestDownload for a firmware file.")
    download_parser.add_argument("file", help="Firmware binary path.")
    download_parser.add_argument("--address", type=lambda value: int(value, 0), default=0, help="Download address. 0 lets bootloader choose inactive slot.")

    boot_info_parser = subparsers.add_parser("boot-info", help="Enter programming session and print boot metadata.")

    cloud_parser = subparsers.add_parser("cloud-selftest", help="Simulate cloud ACK for APP self-test confirmation.")
    cloud_parser.add_argument("--listen-timeout", type=float, default=20.0, help="Seconds to wait for APP_SELFTEST_REQ.")
    cloud_parser.add_argument("--confirm-timeout", type=float, default=5.0, help="Seconds to wait for APP_CONFIRMED after ACK.")

    flow_parser = subparsers.add_parser("flow", help="Run combined diagnostic flows.")
    flow_parser.add_argument("name", choices=["boot-info", "erase-inactive", "program-inactive"], help="Flow name.")
    flow_parser.add_argument("file", nargs="?", help="Firmware binary path for program-inactive.")
    flow_parser.add_argument("--address", type=lambda value: int(value, 0), default=0, help="Download address. 0 lets bootloader choose inactive slot.")
    flow_parser.add_argument("--no-erase", action="store_true", help="Skip erase before program-inactive.")
    flow_parser.add_argument("--verbose-transfer", action="store_true", help="Print every TransferData request and response.")
    flow_parser.add_argument("--verify-routine", action="store_true", help="Use 0x31 FF01 to verify CRC and mark PENDING instead of 0x37.")
    flow_parser.add_argument("--confirm-after-reset", action="store_true", help="Reset after programming and simulate cloud self-test ACK.")
    flow_parser.add_argument("--allow-slot-mismatch", action="store_true", help="Allow programming an image whose vector table does not match the inactive slot.")
    flow_parser.add_argument("--listen-timeout", type=float, default=20.0, help="Seconds to wait for APP_SELFTEST_REQ.")
    flow_parser.add_argument("--confirm-timeout", type=float, default=5.0, help="Seconds to wait for APP_CONFIRMED after ACK.")

    fault_parser = subparsers.add_parser("fault", help="Run negative test flows for week 2 rollback validation.")
    fault_parser.add_argument("name", choices=["incomplete-transfer", "wrong-block", "bad-crc", "no-confirm", "security-denied", "out-of-range"], help="Fault case name.")
    fault_parser.add_argument("file", help="Firmware binary path.")
    fault_parser.add_argument("--address", type=lambda value: int(value, 0), default=0, help="Download address. 0 lets bootloader choose inactive slot.")
    fault_parser.add_argument("--no-erase", action="store_true", help="Skip erase before the fault flow.")
    fault_parser.add_argument("--verbose-transfer", action="store_true", help="Print every TransferData request and response.")
    fault_parser.add_argument("--listen-timeout", type=float, default=45.0, help="Seconds to listen for APP self-test output and rollback.")

    args = parser.parse_args()
    if args.command == "security" and args.action == "unlock":
        try:
            return run_unlock(args)
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    if args.command == "boot-info" or (args.command == "flow" and args.name == "boot-info"):
        try:
            return run_boot_info_flow(args)
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    if args.command == "flow" and args.name == "erase-inactive":
        try:
            return run_erase_flow(args)
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    if args.command == "flow" and args.name == "program-inactive":
        if args.file is None:
            print("flow program-inactive requires a firmware binary path", file=sys.stderr)
            return 2
        try:
            return run_program_flow(args)
        except OSError as exc:
            print(f"File error: {exc}", file=sys.stderr)
            return 2
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    if args.command == "fault":
        try:
            return run_fault_flow(args)
        except OSError as exc:
            print(f"File error: {exc}", file=sys.stderr)
            return 2
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    if args.command == "cloud-selftest":
        try:
            return run_cloud_selftest(args)
        except RuntimeError as exc:
            print(f"Serial error: {exc}", file=sys.stderr)
            return 2

    request = build_request(args)
    print(f"TX: {frame_to_hex(request)}")

    try:
        timeout = args.routine_timeout if args.command in ("routine", "download") else args.timeout
        if args.command == "routine" and args.name == "verify-inactive-crc":
            timeout = args.routine_timeout
        response = transact(args.port, args.baudrate, request, timeout, args.response_delay)
    except OSError as exc:
        print(f"File error: {exc}", file=sys.stderr)
        return 2
    except RuntimeError as exc:
        print(f"Serial error: {exc}", file=sys.stderr)
        return 2

    print(f"RX: {frame_to_hex(response)}")
    print(describe_response(response))
    if args.command == "routine" and args.name == "boot-info":
        info = decode_boot_info_response(response)
        if info is not None:
            print_boot_info(info)
    return 0 if response else 1


if __name__ == "__main__":
    raise SystemExit(main())

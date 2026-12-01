#!/usr/bin/env python3
"""Check IC-7300 and IC-7300MK2 basic CAT reads against a loopback CI-V radio."""

from pathlib import Path
import socketserver
import subprocess
import sys
import threading


class CivMock(socketserver.BaseRequestHandler):
    def handle(self):
        frame, channel = self.request
        if not frame.startswith(b"\xfe\xfe") or not frame.endswith(b"\xfd") or len(frame) < 6:
            self.server.unexpected.append(frame.hex(" "))
            return
        address, controller = frame[2:4]
        command = frame[4:-1]
        self.server.commands.append(command)
        if address != self.server.address or controller != 0xE0:
            self.server.unexpected.append(frame.hex(" "))
            return

        if command == b"\x03":
            response = command + self.server.frequencies[self.server.vfo]
        elif command in (b"\x25\x00", b"\x25\x01"):
            response = command + self.server.frequencies[self.server.vfo ^ command[1]]
        elif command in (b"\x26\x00", b"\x26\x01"):
            # USB, data mode on, filter 1.
            response = command + b"\x01\x01\x01"
        elif command == b"\x04":
            response = command + b"\x01\x01"
        elif command == b"\x1a\x06":
            response = command + b"\x01"
        elif command == b"\x1a\x03":
            # DSP filter width index 28 maps to 2400 Hz.
            response = command + b"\x28"
        elif command in (b"\x07\x00", b"\x07\x01"):
            self.server.vfo = command[1]
            response = b"\xfb"
        else:
            self.server.unexpected.append(command.hex(" "))
            response = b"\xfa"

        # The vendored CI-V parser reads one byte at a time. Single-byte
        # datagrams on loopback emulate serial bytes without a COM driver.
        packet = b"\xfe\xfe" + bytes((controller, address)) + response + b"\xfd"
        for byte in packet:
            channel.sendto(bytes((byte,)), self.client_address)

def test_model(rigctl, model, address):
    with socketserver.UDPServer(("127.0.0.1", 0), CivMock) as server:
        server.address = address
        # Two distinct frequencies keep the Hamlib startup probe from
        # temporarily retuning one VFO while identifying the active VFO.
        server.frequencies = (bytes.fromhex("00 40 07 14 00"), bytes.fromhex("00 40 07 07 00"))
        server.vfo = 0
        server.commands = []
        server.unexpected = []
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            result = subprocess.run(
                [str(rigctl), "-m", str(model), "-r", f"127.0.0.1:{server.server_address[1]}",
                 "-n", "-C", "timeout=500,retry=0,cache_timeout=0,auto_power_on=0,auto_power_off=0", "--", "f", "m"],
                capture_output=True, text=True, timeout=12,
            )
        finally:
            server.shutdown()
            worker.join()

    expected = ["14074000", "PKTUSB", "2400"]
    commands = server.commands
    if (result.returncode or result.stdout.splitlines() != expected or server.unexpected
            or b"\x25\x00" not in commands
            or not any(command.startswith((b"\x26", b"\x04")) for command in commands)):
        print(f"Model {model}, CI-V {address:02X}h failed", file=sys.stderr)
        print(result.stdout + result.stderr, file=sys.stderr)
        print(f"Unexpected frames: {server.unexpected}", file=sys.stderr)
        print("CI-V trace: " + "; ".join(c.hex(" ") for c in commands), file=sys.stderr)
        return False

    print(f"Model {model}, CI-V {address:02X}h: frequency and USB data mode read correctly")
    return True


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "--classic-only"):
        sys.exit("Usage: python scripts/test-ic7300mk2-cat.py <rebuilt rigctl> [--classic-only]")

    rigctl = Path(sys.argv[1]).resolve(strict=True)
    models = [(3073, 0x94)]
    if len(sys.argv) == 2:
        models.append((3094, 0xB6))
    results = [test_model(rigctl, *model) for model in models]
    sys.exit(0 if all(results) else 1)

#!/usr/bin/env python3
"""Run the FTX-1 CAT regression against a rebuilt rigctl using loopback TCP."""

from pathlib import Path
import socketserver
import subprocess
import sys
import threading


class Ftx1Mock(socketserver.StreamRequestHandler):
    def handle(self):
        freq = {"0": 14074000, "1": 7074000}
        width = {"0": "13", "1": "17"}
        offset = {"0": 70, "1": -91}
        clarifier = {"0": "00", "1": "01"}
        tx_side = "0"
        ptt = "0"
        pending = b""

        while data := self.request.recv(4096):
            pending += data
            while b";" in pending:
                raw, pending = pending.split(b";", 1)
                if not raw:
                    continue

                command = raw.decode("ascii")
                self.server.commands.append(command)
                op, params = command[:2], command[2:]
                side = params[:1]
                response = ""

                if command in ("AI", "ID", "VS"):
                    response = {"AI": "AI0", "ID": "ID0768", "VS": "VS0"}[command]
                elif command in ("IF", "OI"):
                    side = "0" if op == "IF" else "1"
                    mode = "2" if side == "0" else "C"
                    # Five memory digits, nine frequency digits, and signed clarifier.
                    response = (f"{op}00000{freq[side]:09d}{offset[side]:+05d}"
                                f"{clarifier[side]}{mode}00000")
                elif op in ("FA", "FB"):
                    side = "0" if op == "FA" else "1"
                    if not params:
                        response = f"{op}{freq[side]:09d}"
                    elif len(params) == 9 and params.isdigit():
                        freq[side] = int(params)
                    else:
                        response = "?"
                elif command == "BS113":
                    # Some firmware rejects this documented band recall.
                    # Direct FB tuning must still succeed.
                    response = "?"
                elif command in ("MD0", "MD1"):
                    response = command + ("2" if side == "0" else "C")
                elif command == "MD1C":
                    pass
                elif op == "SH" and side in width:
                    if len(params) == 1:
                        response = f"SH{side}0{width[side]}"
                    elif len(params) == 4 and params[1] == "0":
                        width[side] = params[2:]
                    else:
                        response = "?"
                elif op == "CF" and side in clarifier:
                    if params[1:] == "00":
                        response = f"CF{side}00{clarifier[side]}000"
                    elif len(params) == 8 and params[1:3] == "01":
                        offset[side] = int(params[3:])
                    elif len(params) == 8 and params[1:3] == "00":
                        clarifier[side] = params[3:5]
                    else:
                        response = "?"
                elif command in ("FT0", "FT1"):
                    tx_side = side
                elif command == "FT":
                    response = "FT" + tx_side
                elif command in ("TX0", "TX1"):
                    ptt = side
                elif command == "TX":
                    response = "TX" + ptt
                else:
                    self.server.unexpected.append(command)
                    response = "?"

                if response:
                    self.request.sendall((response + ";").encode("ascii"))


def main(rigctl):
    commands = (
        "v f Main m Sub "
        "F Sub 144174000 S Main 1 Sub s Main "
        "I currVFO 144176000 i currVFO M Sub PKTUSB 3200 m Sub "
        "J Main -1234 j Main Z Sub 3456 z Sub "
        "U Sub RIT 1 u Sub RIT u Sub XIT "
        "T Main 1 t Main T Main 0 t Main S Main 0 Main s Main"
    )
    expected_output = [
        "Main", "14074000", "PKTUSB", "2400", "1", "Sub", "144176000",
        "PKTUSB", "3200", "-1234", "3456", "1", "1", "1", "0", "0", "Main",
    ]
    required = {
        "IF", "OI", "SH1", "BS113", "FB144174000", "FT1", "FB144176000",
        "SH1019", "CF001-1234", "CF101+3456", "CF10011000", "TX1", "TX0", "FT0",
    }
    with socketserver.TCPServer(("127.0.0.1", 0), Ftx1Mock) as server:
        server.commands = []
        server.unexpected = []
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            result = subprocess.run(
                [str(rigctl), "-m", "1046", "-r", f"127.0.0.1:{server.server_address[1]}",
                 "-o", "-n", "-C", "timeout=400,retry=0", "--", *commands.split()],
                capture_output=True, text=True, timeout=25,
            )
        finally:
            server.shutdown()
            worker.join()

    missing = required.difference(server.commands)
    if (result.returncode or result.stdout.splitlines() != expected_output
            or missing or server.unexpected):
        print(result.stdout + result.stderr, file=sys.stderr)
        print(f"Missing commands: {sorted(missing)}", file=sys.stderr)
        print(f"Unexpected commands: {server.unexpected}", file=sys.stderr)
        print(f"CAT trace: {'; '.join(server.commands)}", file=sys.stderr)
        return 1

    print("FTX-1 CAT loopback passed")
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: python scripts/test-ftx1-cat.py <path to rebuilt rigctl>")
    sys.exit(main(Path(sys.argv[1]).resolve(strict=True)))

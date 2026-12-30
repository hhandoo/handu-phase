#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""SEC-001 (b): a program run must open no network sockets (Windows, no administrator rights).

  python -I tools/release/netcheck.py [--seconds N] [--interval-ms MS] [--expect-sockets]
                                      [--expect-exit CODE] [--min-processes N] [--cwd DIR]
                                      -- PROGRAM [ARGS...]

Starts PROGRAM, then samples the operating system's TCP and UDP tables (GetExtendedTcpTable and
GetExtendedUdpTable, IPv4 and IPv6, every state including listening sockets) every MS
milliseconds until the program exits or N seconds have passed (the program is then stopped). Any
row owned by the program or by a process it started (followed through the process snapshot) is a
finding. The run passes when no socket was seen; with --expect-sockets it passes only when at least
one was seen (used by the self-test that proves the sampler detects sockets). With
--min-processes the run also fails unless at least N processes (PROGRAM included) were seen, which
proves that the child processes doing the work ran while the sampler watched.

Limits: a socket that opens and closes between two samples is not seen, and traffic without a
socket table entry (for example name resolution done by a system service on the program's
behalf) is not visible here. A packet capture closes these gaps but needs administrator rights;
the procedure is in docs/release.md and is BLOCKED on machines without them.

Exit codes: 0 pass, 1 findings (or no socket with --expect-sockets, an unexpected exit code or
fewer processes than --min-processes), 2 usage error or not Windows.
"""

from __future__ import annotations

import argparse
import ctypes
import ipaddress
import socket
import struct
import subprocess
import sys
import tempfile
import time
from ctypes import wintypes
from pathlib import Path

NAME = "netcheck"
OUTPUT_TAIL_LINES = 40  # lines of the program's output shown when it exits unexpectedly

AF_INET = 2
AF_INET6 = 23
TCP_TABLE_OWNER_PID_ALL = 5
UDP_TABLE_OWNER_PID = 1
ERROR_INSUFFICIENT_BUFFER = 122
TH32CS_SNAPPROCESS = 0x00000002
TCP_STATES = {1: "CLOSED", 2: "LISTEN", 3: "SYN_SENT", 4: "SYN_RCVD", 5: "ESTABLISHED", 6: "FIN_WAIT1",
              7: "FIN_WAIT2", 8: "CLOSE_WAIT", 9: "CLOSING", 10: "LAST_ACK", 11: "TIME_WAIT", 12: "DELETE_TCB"}


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD),
                ("cntThreads", wintypes.DWORD), ("th32ParentProcessID", wintypes.DWORD),
                ("pcPriClassBase", ctypes.c_long), ("dwFlags", wintypes.DWORD),
                ("szExeFile", ctypes.c_wchar * 260)]


class Sampler:
    def __init__(self) -> None:
        self.iphlpapi = ctypes.WinDLL("iphlpapi.dll")
        self.kernel32 = ctypes.WinDLL("kernel32.dll", use_last_error=True)
        for fn in (self.iphlpapi.GetExtendedTcpTable, self.iphlpapi.GetExtendedUdpTable):
            fn.restype = wintypes.DWORD
            fn.argtypes = [ctypes.c_void_p, ctypes.POINTER(wintypes.DWORD), wintypes.BOOL, wintypes.ULONG,
                           ctypes.c_int, wintypes.ULONG]
        self.kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        self.kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
        self.kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
        self.kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
        self.kernel32.CloseHandle.argtypes = [wintypes.HANDLE]

    def _table(self, fn, family: int, table_class: int) -> bytes:
        size = wintypes.DWORD(0)
        for _ in range(8):
            buffer = ctypes.create_string_buffer(max(size.value, 4))
            rc = fn(buffer, ctypes.byref(size), False, family, table_class, 0)
            if rc == 0:
                return buffer.raw[:max(size.value, 4)]
            if rc != ERROR_INSUFFICIENT_BUFFER:
                raise OSError(f"socket table query failed with error {rc}")
        raise OSError("socket table keeps growing")

    def sockets(self) -> list[dict]:
        """Every TCP and UDP socket of every process: {pid, proto, local, remote, state}."""
        rows = []
        data = self._table(self.iphlpapi.GetExtendedTcpTable, AF_INET, TCP_TABLE_OWNER_PID_ALL)
        count, = struct.unpack_from("<I", data, 0)
        for i in range(count):
            state, laddr, lport, raddr, rport, pid = struct.unpack_from("<IIIIII", data, 4 + i * 24)
            rows.append({"pid": pid, "proto": "tcp", "state": TCP_STATES.get(state, str(state)),
                         "local": f"{socket.inet_ntoa(struct.pack('<I', laddr))}:{socket.ntohs(lport & 0xFFFF)}",
                         "remote": f"{socket.inet_ntoa(struct.pack('<I', raddr))}:{socket.ntohs(rport & 0xFFFF)}"})
        data = self._table(self.iphlpapi.GetExtendedTcpTable, AF_INET6, TCP_TABLE_OWNER_PID_ALL)
        count, = struct.unpack_from("<I", data, 0)
        for i in range(count):
            base = 4 + i * 56
            laddr = data[base:base + 16]
            lport, = struct.unpack_from("<I", data, base + 20)
            raddr = data[base + 24:base + 40]
            rport, state, pid = struct.unpack_from("<III", data, base + 44)
            rows.append({"pid": pid, "proto": "tcp6", "state": TCP_STATES.get(state, str(state)),
                         "local": f"[{ipaddress.IPv6Address(laddr)}]:{socket.ntohs(lport & 0xFFFF)}",
                         "remote": f"[{ipaddress.IPv6Address(raddr)}]:{socket.ntohs(rport & 0xFFFF)}"})
        data = self._table(self.iphlpapi.GetExtendedUdpTable, AF_INET, UDP_TABLE_OWNER_PID)
        count, = struct.unpack_from("<I", data, 0)
        for i in range(count):
            laddr, lport, pid = struct.unpack_from("<III", data, 4 + i * 12)
            rows.append({"pid": pid, "proto": "udp", "state": "",
                         "local": f"{socket.inet_ntoa(struct.pack('<I', laddr))}:{socket.ntohs(lport & 0xFFFF)}",
                         "remote": ""})
        data = self._table(self.iphlpapi.GetExtendedUdpTable, AF_INET6, UDP_TABLE_OWNER_PID)
        count, = struct.unpack_from("<I", data, 0)
        for i in range(count):
            base = 4 + i * 28
            laddr = data[base:base + 16]
            lport, pid = struct.unpack_from("<II", data, base + 20)
            rows.append({"pid": pid, "proto": "udp6", "state": "",
                         "local": f"[{ipaddress.IPv6Address(laddr)}]:{socket.ntohs(lport & 0xFFFF)}",
                         "remote": ""})
        return rows

    def parents(self) -> dict[int, int]:
        """{pid: parent pid} of every running process."""
        snap = self.kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
        if snap in (None, wintypes.HANDLE(-1).value):
            raise OSError(f"process snapshot failed with error {ctypes.get_last_error()}")
        result = {}
        try:
            entry = PROCESSENTRY32W()
            entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
            ok = self.kernel32.Process32FirstW(snap, ctypes.byref(entry))
            while ok:
                result[entry.th32ProcessID] = entry.th32ParentProcessID
                ok = self.kernel32.Process32NextW(snap, ctypes.byref(entry))
        finally:
            self.kernel32.CloseHandle(snap)
        return result


def run(command: list[str], seconds: float, interval_ms: int, cwd: Path | None) -> dict:
    sampler = Sampler()
    started = time.monotonic()
    # The program's output goes to a temporary file, so that an unexpected exit can be explained.
    output = tempfile.TemporaryFile()
    proc = subprocess.Popen(command, cwd=str(cwd) if cwd else None, stdin=subprocess.DEVNULL,
                            stdout=output, stderr=subprocess.STDOUT)
    tree = {proc.pid}
    findings: dict[tuple, dict] = {}
    samples = 0
    stopped = False
    while True:
        try:
            parents = sampler.parents()
            grew = True
            while grew:  # descendants started since the last sample
                grew = False
                for pid, parent in parents.items():
                    if parent in tree and pid not in tree and pid != parent:
                        tree.add(pid)
                        grew = True
            for row in sampler.sockets():
                if row["pid"] in tree:
                    findings[(row["pid"], row["proto"], row["local"], row["remote"])] = row
            samples += 1
        except OSError as e:
            proc.kill()
            proc.wait()
            raise SystemExit(f"{NAME}: {e}")
        if proc.poll() is not None:
            break
        if time.monotonic() - started >= seconds:
            proc.kill()
            stopped = True
            proc.wait()
            break
        time.sleep(interval_ms / 1000.0)
    output.seek(0)
    text = output.read().decode("utf-8", errors="replace")
    output.close()
    return {"samples": samples, "findings": sorted(findings.values(), key=lambda r: (r["pid"], r["proto"], r["local"])),
            "processes": len(tree), "exit_code": proc.returncode, "stopped": stopped,
            "elapsed": time.monotonic() - started, "output": text}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--seconds", type=float, default=10.0)
    parser.add_argument("--interval-ms", type=int, default=20)
    parser.add_argument("--expect-sockets", action="store_true")
    parser.add_argument("--expect-exit", type=int, default=None)
    parser.add_argument("--min-processes", type=int, default=None)
    parser.add_argument("--cwd", type=Path)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    if not command:
        parser.error("no program given")
    if sys.platform != "win32":
        print(f"{NAME}: Windows only", file=sys.stderr)
        return 2
    if Path(command[0]).exists():
        command[0] = str(Path(command[0]).resolve())  # relative to the caller, not to --cwd
    try:
        result = run(command, args.seconds, args.interval_ms, args.cwd)
    except OSError as e:
        print(f"{NAME}: cannot start {command[0]}: {e}", file=sys.stderr)
        return 2
    program = Path(command[0]).name
    for row in result["findings"]:
        print(f"{NAME}: socket pid={row['pid']} {row['proto']} {row['state']} local={row['local']} "
              f"remote={row['remote']}".replace("  ", " "))
    status = "stopped after the time limit" if result["stopped"] else f"exit code {result['exit_code']}"
    print(f"{NAME}: {program}: {result['samples']} samples over {result['elapsed']:.1f} s "
          f"({args.interval_ms} ms interval), {result['processes']} process(es), {status}, "
          f"{len(result['findings'])} socket(s)")
    failed = False
    if args.expect_sockets:
        failed = not result["findings"]
    else:
        failed = bool(result["findings"])
    if args.expect_exit is not None and (result["stopped"] or result["exit_code"] != args.expect_exit):
        print(f"{NAME}: expected exit code {args.expect_exit}")
        lines = [line for line in result["output"].splitlines() if line.strip()]
        if lines:
            print(f"{NAME}: last lines of the program's output:")
            for line in lines[-OUTPUT_TAIL_LINES:]:
                print(f"{NAME}: | {line}")
        failed = True
    if args.min_processes is not None and result["processes"] < args.min_processes:
        print(f"{NAME}: expected at least {args.min_processes} process(es)")
        failed = True
    print(f"{NAME}: {'FAIL' if failed else 'PASS'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

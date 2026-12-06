#!/usr/bin/env python3
# FreeRDP: A Remote Desktop Protocol Implementation
# Drives an sdl-freerdp started with /control: commands in, replies out, one JSON line each.
#
# Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
r"""Drive an sdl-freerdp started with /control.

  sdl-control.py relay [DOOR]               the door on stdin and stdout: what a program writes
                                            goes to the client, what the client answers comes out
                                            (over ssh: ssh host sdl-control.py relay)
  sdl-control.py call [DOOR] CMD [ARG...]   one command, its reply printed as JSON; the exit
                                            code is 0 when it says ok
  sdl-control.py run "PROGRAM ARGS" CMD [ARG...]   the same with a client this starts with
                                            /control:stdio (e.g. "ssh nuc sdl-freerdp /cert:ignore")
  sdl-control.py list [--json] [DOOR...]    every door of this user that answers: path, pid, state,
                                            since when, the servers it allows (a door at a path of
                                            its own: give it). A visit counts as a controller for
                                            the door's lease, as any reader does.

The client: sdl-freerdp /control[:<path>|stdio] /control-allow:<host[:port]>[,...]
[/control-defaults:<file>] [/control-lease:<minutes>] [defaults for every connect]. Without
/control-allow every connect is refused; put /u and /p in the defaults file (mode 600), not in a
connect. Commands: codecs, state, stats, connect ARGS, disconnect, wait connected|ended [SECONDS],
quit, help.

DOOR: the client's socket (Linux, macOS) or pipe (Windows: \\.\pipe\sdl-freerdp-<pid>.control, a
bare name works too); without it the one sdl-freerdp-<pid>.control.sock in $XDG_RUNTIME_DIR or
$TMPDIR, on Windows the one such pipe. As a module: Control.door(path) or Control.start(argv), then
call(), wait_state() and close(). Only the Python standard library is used.
"""

import argparse
import glob
import json
import os
import queue
import re
import shlex
import socket
import subprocess
import sys
import threading
import time

SCHEMA = "freerdp-sdl-control"
VERSION = 1
PIPE_PREFIX = "\\\\.\\pipe\\"
WINDOWS = sys.platform == "win32"


def pipe_name(path):
    return path if path.startswith(PIPE_PREFIX) else PIPE_PREFIX + path


def all_doors():
    """the doors at the default places: this user's sockets, or (Windows) the pipes"""
    if WINDOWS:
        return sorted(PIPE_PREFIX + n for n in os.listdir(PIPE_PREFIX) if re.fullmatch(r"sdl-freerdp-\d+\.control", n))
    found = []
    for variable in ("XDG_RUNTIME_DIR", "TMPDIR"):
        directory = os.environ.get(variable)
        if directory:
            found += glob.glob(os.path.join(directory, "sdl-freerdp-*.control.sock"))
    return sorted(set(found))


def find_door():
    found = all_doors()
    if len(found) != 1:
        raise SystemExit("give the %s: %s" % ("pipe" if WINDOWS else "socket",
                                             "none found" if not found else "several: " + ", ".join(found)))
    return found[0]


def check_pipe_server(pipe, name):
    """Windows: refuse a pipe whose server is not the process its name says (a squatter)."""
    m = re.search(r"sdl-freerdp-(\d+)\.control$", name)
    if not m:
        print("note: %s has no pid in its name: the server is not checked" % name, file=sys.stderr)
        return
    import ctypes
    import msvcrt
    from ctypes import wintypes

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    get = kernel32.GetNamedPipeServerProcessId
    get.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.ULONG))
    get.restype = wintypes.BOOL
    server = wintypes.ULONG(0)
    if not get(msvcrt.get_osfhandle(pipe.fileno()), ctypes.byref(server)):
        raise SystemExit("GetNamedPipeServerProcessId failed: error %d" % ctypes.get_last_error())
    if server.value != int(m.group(1)):
        raise SystemExit("%s is served by pid %d, not %s: not the client's pipe" % (name, server.value, m.group(1)))


class Door:
    """The client's socket or pipe, as bytes in and out."""

    def __init__(self, path):
        self.sock = None
        self.pipe = None
        if WINDOWS:
            name = pipe_name(path)
            self.pipe = open(name, "r+b", buffering=0)
            check_pipe_server(self.pipe, name)
            return
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(path)

    def read(self, size=65536):
        return self.pipe.read(size) if self.pipe else self.sock.recv(size)

    def write(self, data):
        if self.pipe:
            self.pipe.write(data)
            self.pipe.flush()
        else:
            self.sock.sendall(data)

    def close(self):
        # shutdown first: a thread blocked in recv() keeps the socket open past close(), and the
        # client would not see this reader leave
        if self.sock:
            try:
                self.sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        try:
            (self.pipe or self.sock).close()
        except OSError:
            pass


class Control:
    """A client's /control door: call() sends a command and waits for its reply."""

    def __init__(self, read, write, closer):
        self._write = write
        self._closer = closer
        self._replies = queue.Queue()
        self._next = 1
        self.hello = None
        self.lines = []  # every line read, for the record
        threading.Thread(target=self._reader, args=(read,), daemon=True).start()
        self.hello = self._get(30)
        if not self.hello or self.hello.get("event") != "hello":
            raise RuntimeError("no hello from the client: %r" % (self.hello,))
        if self.hello.get("schema") != SCHEMA or self.hello.get("version") != VERSION:
            raise RuntimeError("not %s v%d: %r" % (SCHEMA, VERSION, self.hello))

    @classmethod
    def door(cls, path=None):
        d = Door(path or find_door())
        return cls(d.read, d.write, d.close)

    @classmethod
    def start(cls, argv, stderr=None):
        """argv: a program that ends in a client with /control:stdio (added when missing)."""
        argv = list(argv)
        if not any(a.endswith("control:stdio") for a in argv):
            argv.append("/control:stdio")
        process = subprocess.Popen(argv, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=stderr)
        control = cls(process.stdout.read1, lambda b: (process.stdin.write(b), process.stdin.flush()),
                      lambda: process.stdin.close())
        control.process = process
        return control

    def _reader(self, read):
        buffer = b""
        while True:
            try:
                data = read(65536)
            except (OSError, ValueError):
                data = b""
            if not data:
                self._replies.put(None)
                return
            buffer += data
            while b"\n" in buffer:
                raw, buffer = buffer.split(b"\n", 1)
                text = raw.decode("utf-8", errors="replace")
                self.lines.append(text)
                try:
                    self._replies.put(json.loads(text))
                except ValueError:
                    self._replies.put({"ok": False, "error": "not JSON from the client: " + text})

    def _get(self, timeout):
        try:
            return self._replies.get(timeout=timeout)
        except queue.Empty:
            return None

    def call(self, cmd, args=None, timeout=60):
        """Send cmd (args: a list of strings) and return its reply, a dict."""
        number = self._next
        self._next += 1
        message = {"id": number, "cmd": cmd}
        if args is not None:
            message["args"] = list(args)
        self._write((json.dumps(message) + "\n").encode("utf-8"))
        until = time.monotonic() + timeout
        while True:
            left = until - time.monotonic()
            if left <= 0:
                raise TimeoutError("no reply to %s in %d s" % (cmd, timeout))
            reply = self._get(left)
            if reply is None:
                raise EOFError("the client closed the door before it answered %s" % cmd)
            if reply.get("id") == number:
                return reply

    def wait(self, phase, seconds=30):
        """The client's own wait: the reply when the session is connected or ended (reached), or
        when seconds (at most 120) ran out."""
        return self.call("wait", [phase, str(int(seconds))], timeout=seconds + 30)

    def wait_state(self, states, timeout=60, every=0.5):
        """Ask for the state until it is one of states; return the last reply."""
        if isinstance(states, str):
            states = (states,)
        until = time.monotonic() + timeout
        while True:
            reply = self.call("state")
            if reply.get("state") in states or time.monotonic() >= until:
                return reply
            time.sleep(every)

    def close(self):
        self._closer()


def relay(path):
    door = Door(path or find_door())

    def out():
        while True:
            try:
                data = door.read()
            except OSError:
                data = b""
            if not data:
                break
            sys.stdout.buffer.write(data)
            sys.stdout.buffer.flush()
        os._exit(0)

    threading.Thread(target=out, daemon=True).start()
    stdin = sys.stdin.buffer
    while True:
        data = stdin.read1(65536) if hasattr(stdin, "read1") else stdin.readline()
        if not data:
            break
        door.write(data)
    # stdin ended: give the client a moment to answer what was sent, then go
    time.sleep(0.5)
    door.close()
    return 0


def list_doors(paths, as_json):
    rows = []
    for path in paths or all_doors():
        row = {"door": path}
        try:
            control = Control.door(path)
        except (OSError, RuntimeError, SystemExit) as e:
            row["error"] = "no answer: %s" % e
            rows.append(row)
            continue
        try:
            hello = control.hello
            row.update({"pid": hello.get("pid"), "started": hello.get("started"),
                        "allow": hello.get("allow"), "lease_seconds": hello.get("lease_seconds")})
            state = control.call("state", timeout=10)
            for key in ("state", "session", "seconds", "host", "port", "transport", "reason"):
                if key in state:
                    row[key] = state[key]
        except (OSError, RuntimeError, TimeoutError, EOFError) as e:
            row["error"] = str(e)
        finally:
            control.close()
        rows.append(row)
    if as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=1))
    elif not rows:
        print("no door found")
    else:
        for r in rows:
            if "error" in r:
                print("%s  %s" % (r["door"], r["error"]))
                continue
            where = (" %s:%s" % (r.get("host"), r.get("port"))) if r.get("host") else ""
            print("%s  pid %s  %s%s for %s s  (session %s; up since %s; allows %s)" % (
                r["door"], r.get("pid"), r.get("state"), where, r.get("seconds"), r.get("session"),
                r.get("started"), ", ".join(r.get("allow") or []) or "nothing"))
    return 0 if all("error" not in r for r in rows) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="what", required=True)
    r = sub.add_parser("relay")
    r.add_argument("door", nargs="?")
    c = sub.add_parser("call")
    c.add_argument("words", nargs="+", help="[DOOR] CMD [ARG...]")
    u = sub.add_parser("run")
    u.add_argument("program")
    u.add_argument("words", nargs="+", help="CMD [ARG...]")
    li = sub.add_parser("list")
    li.add_argument("--json", action="store_true")
    li.add_argument("doors", nargs="*")
    a = parser.parse_args()

    if a.what == "list":
        return list_doors(a.doors, a.json)

    if a.what == "relay":
        return relay(a.door)
    if a.what == "call":
        words = a.words
        path = None
        if len(words) > 1 and (os.sep in words[0] or words[0].startswith(PIPE_PREFIX) or words[0].endswith(".sock")):
            path, words = words[0], words[1:]
        control = Control.door(path)
    else:
        words = a.words
        control = Control.start(shlex.split(a.program))
    reply = control.call(words[0], words[1:] if len(words) > 1 else None)
    print(json.dumps(reply, ensure_ascii=False))
    control.close()
    return 0 if reply.get("ok") else 1


if __name__ == "__main__":
    sys.exit(main())

# SDL client tools

## sdl-stats-ipc.py: measure the real client

`sdl-freerdp /sdl-stats-ipc[:<path>]` sends the numbers of the stats and info overlay to a local
socket (a named pipe on Windows), once a second, whether the overlay shows or not: one line of JSON per reading
(`"schema": "freerdp-sdl-stats"`, `"version": 1`). `counters` holds every runtime statistic of
the client by name, as exact integers (frames, bytes, decode time sums, RTT, audio delay, ...);
`rows` holds the overlay's own label and value strings. Only the user that runs the client can
connect; what a reader sends is ignored. Without a path the socket is
`$XDG_RUNTIME_DIR/sdl-freerdp-<pid>.stats.sock` (`$TMPDIR` on macOS) and on Windows the pipe
`\\.\pipe\sdl-freerdp-<pid>.stats` (a bare name given on Windows gets the `\\.\pipe\` prefix); the
client logs it at start. A socket path has at most 107 bytes on Linux (103 on macOS), the length of an
AF_UNIX address: the default directories are short, and a longer path given with the option is refused with that reason.

To measure a change A/B, run the same session the same way twice, once per build or setting,
and record a fixed stretch of each: `sdl-stats-ipc.py <socket> --follow --count 60 > a.jsonl`,
then `b.jsonl`. `sdl-stats-ipc.py --summary a.jsonl` prints each counter's first and last value,
its change and its rate per second over the run (decode time per frame is
`RDPGFX_CODECID_<codec>_DECODE_NS_SUM` change over `_PICTURES` change); compare the two
summaries. Counters start over on a reconnect (`connection` grows), so a summary covers the
first connection only. For a quick look: `--rows` (what the overlay shows), `--get NAME...`,
`--rate NAME...`. The script needs only Python 3; `--self-test` checks it without a client.
On Windows the script reads the pipe with plain `open()` (PowerShell: `NamedPipeClientStream`) and
checks that the pipe's server is the process its name says (`GetNamedPipeServerProcessId`), so a
program that took the name first is refused; reads there have no timeout.

To see which stage is slow, record the client's lines (`--follow > run.jsonl`) and a FreeRDP
shadow server's own statistics for the same time (`freerdp-shadow-stats` lines, `server.jsonl`),
then `sdl-stats-ipc.py --join run.jsonl server.jsonl`: per server period it prints what the
server captured, sent, held and how long it encoded and waited for acknowledgements, beside the
client's frame rate, decode time per frame and bandwidth for the same frames. The two are lined up
by the server's frame ids (`GFX_FRAME_ID_FIRST`/`_LAST` there, `RDPGFX_FRAME_ID_LAST` here), never
by clock time: two machines' clocks differ. The connection is the one in the client's
`strings.SERVER_CONNECTION_ID` (sent over the server's statistics channel), else the server's only
connection, else the one given with `--connection`. `time_ms` and `started_at` (each machine's own
clock) are printed for people only.

A FreeRDP shadow server started with `/stats-ipc[:<path>]` has a socket of its own
(`freerdp-shadow-<pid>.stats.sock`, on Windows `\\.\pipe\freerdp-shadow-<pid>.stats`; schema
`freerdp-shadow-stats`): `--server --follow > server.jsonl` records it, `--server --once` prints
its newest line. A server built with the camera (`WITH_SHADOW_CAMERA`) adds a `camera` object to
each client: the host's virtual camera (`sink`, `readers`: apps reading it, -1 when the sink
can't tell) and the client's `devices` (state, `owner`, media type, and `CAMERA_*` counters for the
period: plain names count the period, `_TOTAL` since the device joined, `_NOW` at the period's
end); its refused cameras are listed with their reason. `--camera` prints them as one row per
device.

## sdl-control.py: drive the real client (AI in the loop)

`sdl-freerdp /control[:<path>|stdio]` starts no session: it waits for commands from a program of
the same user, one JSON line each, and answers each with one JSON line (`"schema":
"freerdp-sdl-control"`, `"version": 1` in the first line, the `hello`). A command is
`{"id": 1, "cmd": "connect", "args": ["/v:host", "/u:me", "/p:..."]}` or the same as text for a
person (`connect /v:host /u:me`); its reply carries the id and `"ok"`, with `"error"` when not ok.

| Command | Reply |
|---|---|
| `codecs` | what `/codec-list` prints, as data: the hardware `devices`, then per codec its `decoders` in the order a session tries them (`hardware`, `takes`, `text`) |
| `state` | `idle`, `connecting`, `connected` or `ended`; the session number, the host and port, the `transport` the statistics name (`TCP`, `QUIC (UDP ..., BBRv3)`), and once ended `exit_code`, `exit_tag` and a one-line `reason` |
| `stats` | the newest `/sdl-stats-ipc` line of the session (the same schema), or `null` |
| `connect <args>` | the arguments of a normal start; the reply comes once they were read (`connecting`); poll `state` for `connected` or `ended` |
| `disconnect` | the reply comes once the session has ended |
| `quit` | `"bye": true`, then the client ends with exit code 0 |

A connect runs without a window (no display at all: SDL draws off screen), without dialogs and
without grabbing input. What a dialog would ask fails the connect with the reason (an untrusted
certificate: give `/cert:ignore` or `/cert:tofu`; NLA without `/u` and `/p`). Arguments given
with `/control` itself are put before each connect's (`sdl-freerdp /cert:ignore /control:stdio`);
a host there is refused. One session at a time. No reply and no log line repeats a connect's
arguments: they may hold a password.

The door has the rules of `/sdl-stats-ipc` (this user only, 0600 socket, a path or pipe name in use
is refused); without a path it is `sdl-freerdp-<pid>.control.sock` beside the stats socket, on
Windows `\\.\pipe\sdl-freerdp-<pid>.control`. Several programs may hold it at once. With
`/control:stdio` the commands come on stdin and the replies on stdout, which then carries nothing
else (the log goes to stderr); the end of stdin quits.

`sdl-control.py relay [DOOR]` joins the door to stdin and stdout, so an agent drives a client that
runs on another machine over ssh: `ssh host python3 sdl-control.py relay`. `sdl-control.py call
[DOOR] state` sends one command; `sdl-control.py run "ssh host sdl-freerdp /cert:ignore" codecs`
starts a client with `/control:stdio` for one. As a module, `Control.door(path)` or
`Control.start(argv)` gives `call(cmd, args)` and `wait_state(states, timeout)`.

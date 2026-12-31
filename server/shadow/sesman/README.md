# freerdp-shadow-sesman

Route each RDP connection to the desktop session (GNOME, or KDE Plasma) of the user it names.

```
client --TCP 3389--> freerdp-shadow-sesman (root) --unix socket--> freerdp-shadow-cli
                                                        (in the user's systemd manager,
                                                         sharing the user's GNOME Shell
                                                         through Mutter's ScreenCast and
                                                         RemoteDesktop APIs)
```

The client's first packet (the X.224 Connection Request) names the user in its
cookie, `Cookie: mstshash=<user>`. The session manager reads that packet and nothing else:

1. finds the user (or the one local user whose name starts with the cookie,
   since some clients cut it short);
2. finds the user's GNOME Shell, KDE Plasma or sway (one they started themselves too); without one,
   users of `--headless-group` get a headless session of the desktop they chose (see
   [Choosing the desktop](#choosing-the-desktop); a system unit with a PAM session, so logind
   registers it and the user's systemd manager stays up), others are refused;
3. starts FreeRDP's shadow server (the Mutter backend for GNOME, the KWin backend for
   Plasma) in the user's own systemd manager unless it already listens on
   `/run/user/<uid>/freerdp-sesman-shadow-<desktop>.sock`;
4. hands it the packet, drops to the user and copies the bytes both ways.

Once the client has logged in, the shadow server may ask for a second descriptor of the client's TCP
socket. It only looks at it, to see whether the client's line is alive while a key is held down
(`sesman_life.h`). An older shadow server doesn't ask, and an older session manager doesn't offer it.

TLS and the login (PAM, the session's owner only) happen in the shadow server:
the session manager never sees a password, and every client works (nothing is
redirected).

## Build

`-DWITH_SHADOW_MUTTER=ON -DWITH_SHADOW_SESMAN=ON` (Linux), `-DWITH_SHADOW_KWIN=ON` for KDE
Plasma and `-DWITH_SHADOW_WLROOTS=ON` for sway (any one backend is enough to build it). Headless
GNOME sessions use the Mutter backend's virtual monitor (`FREERDP_SHADOW_MUTTER_VIRTUAL`), so
the clients draw the cursor. Needs Mutter >= 45 for GNOME, KWin >= 6.8 for Plasma, sway >= 1.12
for sway, systemd (logind, user managers, `systemd-run --machine=<user>@.host`) and PAM.

## Choosing the desktop

A headless session the session manager starts is `--headless-desktop` (`gnome` by default),
unless the user chose another in `~/.config/freerdp/sesman/desktop`, one word: `gnome`,
`plasma` (`kde` means the same), `sway` or `soul`. The file is read as the user,
at each connection; a missing file means `--headless-desktop`, and an unknown word means
`--headless-desktop` plus one log line. `sway` and `soul` run beside any other
desktop: a user who names one of them gets it, started when it doesn't run. Otherwise a user who
already runs a desktop gets that one; of several that run, the chosen one.

Each desktop has a shadow server of its own, so they can run side by side:

| Desktop | Unit in the user's manager, and socket in `/run/user/<uid>/` |
|---|---|
| GNOME | `freerdp-sesman-shadow-gnome` + `.service`, `.sock` |
| KDE Plasma | `freerdp-sesman-shadow-plasma` |
| sway | `freerdp-sesman-shadow-sway` |
| Soul | `freerdp-sesman-shadow-soul` |

QUIC has one server at a time, the first that claims it; the clients of the others use TCP and UDP.

A Plasma session is KWin on its virtual backend at `--headless-size`, with Plasma's classic
boot (`/run/freerdp-sesman/plasma/startkderc`, first in `XDG_CONFIG_DIRS`), as the system
unit `freerdp-sesman-plasma-<user>`. KWin casts its output only while it composites with
OpenGL: KWin 6.8 and newer render in software through `/dev/udmabuf` (the user must be able
to open it), older ones need a DRM render node.

The word `soul` starts [Soul](https://github.com/congzhangzh/soul-desktop), a small wlroots desktop in Python:
the user's own `~/.local/bin/soul desktop`, run as the user in the unit `freerdp-sesman-soul-<user>`. It is
known by its process (`soul-desktop`) and its Wayland socket (`wayland-soul`), so a Soul nested in it for
debugging is never taken for it.

A Plasma or sway the user started themselves (a local login) is shared as it is, mirrored: its
monitors as they are, never resized, no output added (the shadow server is started without
`FREERDP_SHADOW_HEADLESS`, which the session manager sets only for its own headless sessions,
whose outputs follow the clients). The computer's own screen shows what the remote user does.

A sway session is sway on wlroots' headless backend with its pixman renderer (no GPU, no
device) and no input devices but the shadow server's virtual ones, as the system unit
`freerdp-sesman-sway-<user>`; the user's own sway configuration applies, else the system's.
Its output follows the client's size and monitors (the shadow server's wlroots subsystem,
through sway's IPC for extra monitors).

## Headless sessions

A headless desktop started by the session manager keeps running after the client leaves,
so the next connection finds the same desktop. It ends when the user logs out
in it, or with `systemctl stop freerdp-sesman-gnome-<user>` (`freerdp-sesman-plasma-<user>`,
`freerdp-sesman-sway-<user>`).

Without a graphics card Mesa's llvmpipe draws the desktop. For a headless GNOME the session manager
sets `LP_NUM_THREADS=0`: llvmpipe then draws in GNOME Shell's own thread and not in one per CPU,
because those can write into memory that is freed already and crash GNOME Shell. Programs started
in that desktop get the variable too. A value the user has set (`/etc/environment`,
`~/.config/environment.d`, their login shell) stays, e.g. `LP_NUM_THREADS=8`. The first lines of
`journalctl -u freerdp-sesman-gnome-<user>` say which one it is. With a graphics card it changes
nothing.

A desktop that is logged off needs a moment to end, and the user can be back before that (from
another device, for one). The session manager then waits up to 5 seconds for its end and starts
the next one. A shadow server started for the desktop that ends is given up at once and does
not count as a failed start (see below), also when it ends first: a desktop lets go of the bus a
moment before it is gone, and is looked at for up to 0.5 s then.

From the moment GNOME or KDE Plasma says that its session is over (GNOME up to 1.5 s before it
goes), its shadow server takes no new login: its socket has another name (`….sock.away`) and it
refuses new QUIC clients, which then come over TCP and wait here like the others. The clients that
are in stay until the end. A desktop that is still there after 5 s did not end after all: the same
server takes its name back, if that is free, and logins again (`the desktop is still there: logins
again`).

An update of the shadow server takes effect at the next connection: the session manager
sees that the running program is gone from disk and restarts it. The desktop stays; a client
connected to the old server is dropped and reconnects.

A shadow server that ends before it takes connections (a wrong setting, for one) ends the
client's connection at once. The session manager logs `the shadow server of <user> did not
come up on <socket>: code=exited, status=255/EXCEPTION`; the server's own words are in the
user's journal, unit `freerdp-sesman-shadow-<desktop>`. The client gets none of them: it has not logged
in yet.

One connection per user starts a server at a time, and those that wait for it share its
answer. After a start that failed this way, the next one for that user waits: 1 s, then 2, 4, 8,
and 10 s at most, until one succeeds. A server that runs is reached without waiting.

A session started this way has no seat, and polkit takes a session with no seat for a
remote one: what a desktop on a seat may simply do asks for an administrator. GNOME
Software refreshes and updates in the background, so it would bring password dialogs
nobody asked for, and those take the keyboard. It starts in two ways, and the session
manager closes both for these sessions: `/run/freerdp-sesman/xdg` first in
`XDG_CONFIG_DIRS` keeps it out of the autostart, and `systemctl --user mask --runtime`
keeps `gnome-software.service` from starting, until the user's manager ends. So it does
not open from the menu or show up in a search of Activities either. `gnome-software` in
a terminal still starts it, and it then asks like any other program.

## Security notes

- The session manager runs as root, reads at most one 1 KiB packet from a client before
  routing it, and drops to the user before relaying.
- Without `--headless-group`, only users with a running GNOME Shell (or a Plasma of the
  session manager's) are reachable. With it, a client that only names a user of that group
  starts a headless desktop for them *before* any login (the login happens in the shadow
  server): keep the group small, or the port private (SSH tunnel, VPN).

## Use

```
freerdp-shadow-sesman [--port 3389] [--bind <address>[,<address>...]]
           [--missing-address retry|error] [--shadow <freerdp-shadow-cli>]
           [--headless-group <group>] [--headless-desktop gnome|plasma]
           [--headless-size 1920x1080] [--quic[=<port>]]
           [--free-memory-after <minutes>]
           [-- <shadow server options>]
freerdp-shadow-sesman --socket <path> [--socket-group <group>] [the same other options]
```

`--bind` takes up to 5 addresses, separated by commas, an IPv6 address in brackets:
`--bind 127.0.0.1,[::1],192.0.2.2`. The session manager listens on each, on the one `--port`,
TCP and (with `--udp`) RDP's UDP. Without `--bind` it listens on every address. An entry that is
malformed (an empty one, a bracket left open, a number that is no IPv4 or IPv6 address such as
`192.0.2.300`) or given twice stops the start, and the log names it. A host name is resolved when
it is bound.

`--free-memory-after <minutes>` (0, the default: never) goes to each user's shadow server: once
nobody was connected for so long, it gives the memory of the picture back, on both sides about 16
pictures for each monitor. The desktop, its windows and the way in stay; the next client gets a new
picture. GNOME only so far. A shadow server that runs already keeps what it was started with.

An address that cannot be bound when the session manager starts (a VPN interface that comes up
later, a name that does not resolve yet, the port still taken) does what `--missing-address`
says. `retry` (the default): the session manager starts on the others and logs
`192.0.2.2:3388: waiting for the address to appear; trying again every 5 s` (another reason in
its place for anything else), tries again every 5 seconds, and logs
`listening on 192.0.2.2:3388 now (TCP and UDP)` once it can; with none of them there it logs
`no address to listen on yet` and keeps trying. `error`: it does not start, and logs each
address it could not bind and why.

`--quic[=<port>]` (a build with `WITH_QUIC`): each user's shadow server also serves RDP over
QUIC, our own transport (clients ask with `/quic`). Without a port it is the TCP port (`--port`):
one number for TCP, RDP's UDP and QUIC, so forwarding TCP and UDP of that one port is enough, and a
client's bare `/quic` dials the connection's own port. The QUIC connection reaches the shadow
server, which checks the login as it does over TCP. Without `--udp` the session manager starts that
server only for a TCP connection, so a client's first connection is TCP, the next ones may be QUIC.
With `--udp`, a QUIC connection can start the desktop too, see [A QUIC connection starts the
desktop](#a-quic-connection-starts-the-desktop).

With `--udp` (one port, the default way): the session manager's UDP listener owns the port and
tells the two protocols apart by each new sender's first datagram: an RDP-UDP SYN (snSourceAck
FF FF FF FF, the SYN flag, a session's cookie hash; [MS-RDPEUDP] 2.2.2.5) goes to that session's
tunnel, a QUIC v1 Initial (first byte 0xC0-0xCF, version 1, at least 1200 bytes; RFC 9000) to
QUIC, anything else nowhere; later datagrams follow their sender, as WebRTC does (RFC 9443). The
shadow server claims QUIC on the control socket of the first connection it serves, gets one end
of a socket pair, and keeps it for its life; the session manager relays QUIC to it, on the TCP
port, and on `--quic`'s port if another. The shadow server is passed `/quic:sesman`.
Until a shadow server serves QUIC, the session manager refuses each QUIC attempt at once (a
CONNECTION_CLOSE with CONNECTION_REFUSED): the client goes to TCP in one round trip, also where no
ICMP comes back (a mesh VPN, a firewall that drops), which would otherwise cost the client's whole
QUIC timeout. One user at a time: the first user's server serves it, another's logs `the session
manager did not give this server QUIC (another user's server serves it)` and takes TCP and
RDP-UDP only; once the first one ends, the next connection claims it again. A server that only waits
for a login [makes room](#a-quic-connection-starts-the-desktop) for a user who has logged in.

**When a shadow server is gone**, its QUIC clients would hear nothing until their own timeout (30 s).
The user's next server tells them at once, with QUIC's stateless reset (RFC 9000 10.3): the client
sees that its connection is gone and connects again. Both servers make the resets' tokens from one
key of that user, which comes with the answer to the QUIC claim; the session manager derives it
from a master key in `quic-reset.key` in its `StateDirectory=` (`/var/lib/freerdp-shadow-sesman`,
only root reads it). Without that directory the key lasts as long as the session manager; a damaged
file, or one others could read, is replaced. A unit file of your own needs the two `StateDirectory`
lines of `freerdp-shadow-sesman.service`. A reset is never sent for a connection that is alive, only
for connection IDs that can be ours, is shorter than the packet that caused it, and goes out at
most 20 times a second, once a second to one address. While no server serves QUIC, the session
manager answers for the user whose server did last (`quic-last-user`, beside the key). For a user in
the pre-start file it waits 15 s first: their next server is on its way and answers then, so the
client comes back over QUIC, not over TCP.

**Another user's QUIC** reaches the server that holds QUIC once that one has its desktop (while it
only waits for a login, see [below](#a-quic-connection-starts-the-desktop)): the user's name is
inside QUIC's encryption. That server closes the connection right after the client's X.224 cookie,
before any credentials, when the cookie names another user than its own (`a QUIC connection for
another user ... the client connects over TCP`), with a "connect over TCP" close code; the client
then connects over TCP, where the session manager reads the cookie and reaches that user's own
server, and says so (`Connected over TCP, not QUIC: QUIC on this machine is served by another user's
desktop`). The QUIC certificate is that other user's: a client that knows this machine's certificate
goes to TCP without asking about it (TCP checks the certificate as always, against the same saved
entry when QUIC uses the TCP port), and a certificate first accepted over QUIC is saved only once
the user is logged on. Older clients know neither: on a machine with several users, a client older
than these releases that asks for QUIC may be asked about a changed certificate, or fail to log on;
it connects without `/quic`.

### A QUIC connection starts the desktop

With `--udp` and `--quic`: after a boot or a logout, the session manager starts the shadow server of
the user who served QUIC last (`quic-last-user`), as that user and **without a desktop**
(`/sesman-door`). That server waits "at the door": it serves QUIC with the user's own certificate,
checks the login, and only then asks the session manager for the desktop, on the control socket it
got at its start (`sesman_door.h`). The session manager starts the desktop the same way as for a TCP
connection and says that it is there; the same server opens it, and from then on it is a server like
every other. The client stays connected meanwhile: no second connection, no second login. A client
that comes over TCP while a server waits gets that server too.

**When somebody else can be meant** (another member of `--headless-group`, or another account with a
certificate of the shadow server), a server still waits for the user who served QUIC last, but the
session manager hands it only the QUIC clients that show a ticket for that user. Every other client is
refused at once, as when no server serves QUIC, and goes to TCP in one round trip, without a look at
the first user's certificate: a client that has no ticket yet, a browser, an older client. When nobody
else can be meant, all of them are taken. Once the desktop is open, every client is again handed on,
and the server looks at the cookie.

**Tickets** (`libfreerdp/core/quicticket.h`, `sesman_ticket.h`): a client that has logged in over QUIC
gets two, inside the encrypted connection (QUIC's `NEW_TOKEN`), and shows one in the first packet of its
next connection. A ticket is 16 random bytes after a fixed one. It says nothing about the user to
anybody on the way, and no guessed name can be tried on it; only the session manager knows for whom it
made it. It is good for one connection and for 30 days, so a client never shows the same one twice. It
logs nobody in: Retry, certificate and login are as without it, and one that is unknown, old or used
counts as none. The session manager keeps the last eight of each user, as hashes with the user's number
and the time, in `quic-tickets` in its `StateDirectory=` (only root reads it; without that directory
they last as long as the session manager). The client keeps four per server, port and user name in the
`server` folder of its configuration, beside the known certificates, readable by its user only.

**One user has the QUIC port at a time, and a server that only waits makes room.** Another user
connects over TCP; once they have logged in, the session manager asks the waiting server to go. When
nobody is connected to it, it ends, the other user's server claims QUIC in the background, and their
next connection is QUIC; from then on the server that waits after a logout is theirs. With a ticket
no TCP connection is needed: the client's first packet is kept while the waiting server goes and one
for the ticket's user comes up in its place, so two users who come in turn both get QUIC at once.
That happens at most 4 times in 10 minutes, however many tickets somebody has; after that, when a
client is connected to the waiting server, and when no server is there within 4 s, the client goes to
TCP. When a client is connected to the waiting
server, logged in or not, it stays, and the other user has TCP and RDP-UDP until a later login. A
connection without a good login never moves it: a shadow server claims QUIC before the login, so
that claim is refused, and only the word after the login counts (`sesman_udp.h`).

**What this changes on the computer: with `--quic`, the user's own background services
(`systemctl --user`) run from boot and go on after a logout, because the waiting server belongs to
them.** Nothing is switched on for good: no linger, no enabled unit. A child of this service holds
the server and the user's systemd manager, and both end with this service. Without `--quic` nothing
of this runs.

No server waits, and a client's first connection is TCP as before, when

- no user's server has served QUIC on this computer yet: the very first connection to a new computer
  is TCP. "QUIC only" then says that it got no answer;
- another user served QUIC last, or somebody else can be meant and the client has no ticket for the user
  (see above);
- the user is not in `--headless-group`, or their certificate cannot be read (a home that is not
  open before the login). The waiting server never makes a certificate, and changes no file.

The log says why no server waits (`no server waits for a login: ...`), without a user's name. It is
looked at again every 5 minutes; a server that does not come up is tried again after 10 s, then 20,
up to 5 minutes.
While the next server is on its way, the first packet of a new client is kept for it (16 packets, one
for each address, 4 s), so a client that comes back right after a logout stays on QUIC. After an
update of the program, the waiting server ends by itself while nobody is connected, and the new one
is started; with somebody connected it stays.

Security notes, for a server that waits:

- The desktop starts only after a good login, never for a name or a connection. Whoever connects
  has proved their address first (QUIC's Retry, RFC 9000 8.1.2).
- A ticket in a client's first packet only chooses the way, it proves nothing. The proof of the address,
  the certificate check and the login are the same with and without it. Whoever sees the packet can see
  whether the server took the connection, and can use the ticket up by being faster: the client then
  goes to TCP. They learn no name, and cannot test one.
- The number of connections that wait, their time to the login and the time for the desktop to start
  are limited. One connection more is refused at once and goes to TCP.
- The session manager takes the question for a desktop only from the server it started, and the
  kernel names the user it comes from. It starts that user's desktop and no other.

**Pre-start** (`--prestart-file <path>`, default `/etc/freerdp/sesman/prestart`): so that a
client's first connection after a boot, or after an install restarted the shadow server, is QUIC
too, the session manager makes that first connection itself. The file lists users, one per line
(`#` starts a comment; missing or empty: none, the default); the installer writes it, nobody
needs to edit it. Every 10 s while no shadow server serves QUIC, the first listed user with a
desktop running (GNOME Shell, KWin or sway; none is ever started for this) gets their shadow
server started as for a client, and a control-only preamble (version 2): the server claims QUIC
and closes that connection, and logs `the session manager pre-started this server`. The session
manager logs `pre-start <user>: ... starting its shadow server`, then `pre-start <user>: its
shadow server serves QUIC on this session manager's UDP ports`. A try that ends without QUIC
served (a shadow server older than version 2 refuses the preamble) waits longer each time, up to
5 minutes. Nothing new goes on the wire: the client sends what it always sends, and the user's
name only inside QUIC's encryption, after it checked the server's certificate. With `--udp` only.

Without `--udp`, the shadow server binds the QUIC port itself (`/quic:<port>`, on `--bind`'s
addresses with `/quic-address:<addresses>`; every address without `--bind`; not with `--socket`).
Until a user's server holds the port, the session manager holds it and refuses QUIC as above; it
lets the port go before it hands a connection on, and takes it back once no connection is open
and the port is free. A shadow server started some other way while it holds the port finds it
taken and takes TCP only; another user's logs `QUIC: UDP <address>:<port> cannot be opened: held
by pid <pid> (<name>, user <user>) ...`. Open the UDP port in the firewall too.

`--socket <path>` listens on a Unix socket in place of a TCP port (not with `--bind` or
`--port`). Then the file permissions decide who may connect, not whoever can reach a port:
root and the members of `--socket-group` (mode 0660; without it, the session manager's own
group, root for the service). A client comes in over SSH, which opens the socket as the user
who logs in:

```
ssh -L 13388:/run/freerdp-sesman/sesman.socket user@host
sdl-freerdp /v:127.0.0.1:13388 /u:user
```

The directory must exist, and only root may write to it (e.g. the service's
`RuntimeDirectory=`). At start, a socket left by a session manager that is gone is removed. A
socket that something still answers on, or a path that is not a socket, is left alone, and the
session manager exits. A clean stop (SIGTERM, SIGINT, SIGHUP) removes the socket.

`freerdp-shadow-sesman.service` (installed with the server component) runs it as a system service.

The shadow servers it starts get every `FREERDP_SHADOW_*` variable of its own environment
(`Environment=` in a drop-in for the service), up to 32, but `FREERDP_SHADOW_MUTTER_VIRTUAL`,
which it sets for each user itself. A variable it does not pass on is logged. The encoder
settings are one of them, `FREERDP_SHADOW_CODEC`, with the value of `freerdp-shadow-cli`'s
`/codec` (keys separated by commas, each `<codec>:<key>:<value>`; the keys it does not name keep
their defaults), e.g.

```
Environment=FREERDP_SHADOW_CODEC=av1:rate-control:cq,av1:cq-level:26,av1:bitrate:4000,av1:threads:8
```

| Key | Default | Meaning |
|---|---|---|
| `av1:rate-control` | `cq` | `q` constant quality, `cq` the quality up to the bit rate, `cbr`, `vbr` |
| `av1:bitrate` | 12000 | kbit/s, the ceiling of `cq` and the target of `cbr` and `vbr` |
| `av1:cq-level` | 16 | libaom's quality, 0 (libaom's) to 63, lower is better |
| `av1:threads` | 0 | 0 for up to 4 |
| `av1:cpu-used` | 10 | 0 (slowest) to 12 |
| `av1:tile-columns` | 2 | log2, 0 to 6: 2 is four columns, 0 one |
| `av2:rate-control` | `q` | as for AV1; `q` codes at `av2:qp`, key and golden frames finer (cq at qp 100 blurred busy frames) |
| `av2:bitrate` | 10000 | kbit/s, for `cq`, `vbr` and `cbr`; `q` does not use it |
| `av2:qp` | 120 | libavm's quantizer, 0 (libavm's) to 255, lower is better |
| `av2:threads` | up to 4 | 1 to 64 |
| `av2:cpu-used` | 10 | 0 (slowest) to 10 |
| `av2:tile-columns` | 1 | log2, 0 to 6: 1 is two columns |
| `av2:dpb-size` | 4 | reference frames, 1 to 16; libavm keeps 8, each a whole frame |
| `av2:fixed-qp` | `off` | `on`: every frame at `av2:qp`, the key and golden frames too (libavm adds 2 steps to them at 8 bits), always in `q` |
| `h264:rate-control` | `vbr` | `vbr` or `cqp` (H.264 has no other mode) |
| `h264:bitrate` | 10000 | kbit/s, for `vbr` |
| `h264:qp` | 0 | 0 to 51, for `cqp` |

A value with a wrong key changes nothing and is logged.

The sound has settings of its own:

| Variable | Default | Meaning |
|---|---|---|
| `FREERDP_SHADOW_SOUND_PACKET_MS` | 50 | the milliseconds of sound in one wave, 10 to 200 |
| `FREERDP_SHADOW_SOUND_DELAY_LOG` | 30 | seconds between the `sound delay:` lines of each client, 0 for none |

A `sound delay:` line tells how long a wave took from the capture to the client and back (the
client answers each wave when it arrives), and how long the client keeps a wave before it plays it
(its second answer); a client with a sound delay shows it there.

The libraries the shadow server loads read settings of their own. `FREERDP_SHADOW_ENV_<NAME>=<value>`
becomes `<NAME>=<value>` in the shadow server, unless `<NAME>` is set there already, so sesman (and
`shadow.conf`) can pass them on, e.g. a smaller PipeWire buffer for the sound it captures:

```
Environment=FREERDP_SHADOW_ENV_PIPEWIRE_LATENCY=256/48000
```

The shadow server logs each one it sets. It sets them while it reads its settings, before the
capture starts; settings read before that (`WLOG_*`) do not take effect this way.

## Test

`TestSesmanEnv` (ctest) checks which settings are passed on. `test/run-e2e.sh` runs it
against GNOME Shell 50 in a systemd container (see its header): 14 checks.

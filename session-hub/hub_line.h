/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * session hub: the sealed line between a device and the hub
 *
 * Copyright 2026 Cong Zhang <congzhangzh@gmail.com>
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef FREERDP_SESSION_HUB_LINE_H
#define FREERDP_SESSION_HUB_LINE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include <openssl/types.h>

/* One line: a QUIC connection with TLS 1.3 in which BOTH sides show their key (standard client
 * certificates). A key is known by its fingerprint, the SHA-256 of its public half. The sessions'
 * packets travel in DATAGRAM frames, never in a stream: a lost one must not hold up the next.
 * One stream carries short lines of text, the words between a device and the hub. A TCP connection
 * is a stream of its own, a pipe: there every byte counts, and it ends at the helper on each side.
 *
 * The line opens no socket and reads no clock: packets go out through a call, the time (ns,
 * monotonic) comes in with every call. So a test can run it in simulated time. */

#define HUB_FINGERPRINT 65 /* hex and the end */
#define HUB_TEXT_MAX 512   /* one line of text */
/** more words than this wait for the other side: it doesn't read, and the line ends. The longest
 * answer, a list of HUB_DEVICES computers, is a quarter of it */
#define HUB_TEXT_WAITS (64 * 1024)
/** what a session's QUIC sends in its very first packets: the line carries nothing before it
 * can carry this whole */
#define HUB_PACKET_MIN 1200
#define HUB_PIPES 16 /* that the other side may open in one line at a time */
/** What one pipe may send before the receiver says that it passed bytes on. It bounds what waits
 * at the hub, and with a long road also the speed: this much per round trip. The usual value; see
 * hub_tls_pipe_window(). */
#define HUB_PIPE_WINDOW (512 * 1024)

typedef struct hubTls hubTls;
typedef struct hubLine hubLine;
struct hubSealTls;

/** @return nonzero if this key may open a line */
typedef int (*hubMay)(void* user, const char* fingerprint);

/** Key and certificate from two PEM files. */
hubTls* hub_tls_new(int server, const char* keyFile, const char* certFile, hubMay may, void* user);
/** For the lines made after this. */
void hub_tls_pipe_window(hubTls* tls, size_t bytes);
/** For lines from device to device, without the hub: they have another name in the handshake. */
void hub_tls_direct(hubTls* tls);
/** The hub answers browsers too: HTTP/3 with WebTransport on the same UDP port, for pages of these
 * origins (comma separated). A browser can't show a key there, so its first stream carries a
 * TLS 1.3 of its own (hub_seal.h, hub_seal_tls_words()) in which both show theirs, and in it the
 * words. Every further stream is a pipe.
 * May be called again at any time, for lines that come from then on.
 * @param cert the browsers' certificate, at most 14 days long; NULL: the door is closed
 * @param seal kept by the caller */
void hub_tls_web(hubTls* tls, X509* cert, EVP_PKEY* key, const char* origins,
                 const struct hubSealTls* seal);
void hub_tls_free(hubTls* tls);

/** Makes a key and its certificate. The key file is readable by its owner only; neither file may
 * exist already. */
int hub_key_make(const char* keyFile, const char* certFile, char fingerprint[HUB_FINGERPRINT]);
int hub_key_read(const char* certFile, char fingerprint[HUB_FINGERPRINT]);
int hub_fingerprint(const X509* cert, char out[HUB_FINGERPRINT]);

typedef struct
{
	void* user;
	void (*send)(void* user, hubLine* line, const struct sockaddr* to, socklen_t toLen,
	             const uint8_t* data, size_t len);
	/** a session's packet arrived */
	void (*packet)(void* user, hubLine* line, uint32_t flow, const uint8_t* data, size_t len);
	/** a line of text arrived, without its end of line */
	void (*text)(void* user, hubLine* line, const char* text);
	/** Bytes of a pipe, in order; an unknown number is a new pipe. end: no more come. Say
	 * hub_line_pipe_took() once they are passed on: until then the sender gets no new room. */
	void (*pipe)(void* user, hubLine* line, int64_t pipe, const uint8_t* data, size_t len, int end);
	/** So many bytes of hub_line_pipe_write() have left. */
	void (*pipe_sent)(void* user, hubLine* line, int64_t pipe, size_t len);
	/** The pipe is over: both sides said their end, or it broke (HUB_PIPE_BROKEN, or
	 * HUB_PIPE_UNTAKEN as the other side said it). Its number is void now. */
	void (*pipe_gone)(void* user, hubLine* line, int64_t pipe, int broken);
} hubCalls;

typedef struct
{
	uint64_t sent;     /* packets handed to the road */
	uint64_t received; /* packets that came out of it */
	uint64_t dropped;  /* waited too long */
	uint64_t tooBig;   /* larger than the road carries */
	uint64_t byWindow; /* times the congestion window stopped a waiting packet */
	uint64_t byPacing; /* times the pacing stopped one */
	uint64_t waited;   /* ns, all packets together */
	uint64_t waitedMax;
	uint64_t pipeOut; /* bytes of pipes */
	uint64_t pipeIn;
	uint64_t pileMax; /* the most that ever waited in one pipe */
	uint64_t quiet;   /* times "nothing more to send" was told to the congestion control */
	uint64_t window;
	uint64_t inFlight;
	uint64_t rtt;  /* ns, smoothed */
	uint64_t room; /* the largest packet the line carries now */
} hubNumbers;

hubLine* hub_line_connect(const hubTls* tls, const hubCalls* calls, const struct sockaddr* local,
                          socklen_t localLen, const struct sockaddr* remote, socklen_t remoteLen,
                          uint64_t queueLimit, uint64_t now);

#define HUB_FIRST 16
/** The same, and its first packet carries this number: the other side waits for it. */
hubLine* hub_line_connect_as(const hubTls* tls, const hubCalls* calls,
                             const uint8_t first[HUB_FIRST], const struct sockaddr* local,
                             socklen_t localLen, const struct sockaddr* remote, socklen_t remoteLen,
                             uint64_t queueLimit, uint64_t now);
/** Is this a first packet with that number? */
int hub_line_is_first(const uint8_t* data, size_t len, const uint8_t first[HUB_FIRST]);

/** The hub's side, for a first packet. A sender that has not yet proved its address gets one
 * small answer (QUIC's Retry, smaller than what came in) and nothing is kept of it.
 * @param secret for that answer; NULL: none is needed, as in a TCP connection, or when the packet
 * carries a number that only the right one can know
 * @return a line, or NULL: nothing to keep. */
hubLine* hub_line_accept(const hubTls* tls, const hubCalls* calls, const uint8_t* secret,
                         size_t secretLen, const struct sockaddr* local, socklen_t localLen,
                         const struct sockaddr* remote, socklen_t remoteLen, const uint8_t* data,
                         size_t len, uint64_t queueLimit, uint64_t now);

/** Is this packet for this line? By the number in the packet, not by the sender's address. */
int hub_line_owns(const hubLine* line, const uint8_t* data, size_t len);

/** @return 0; anything else: the line has ended, free it */
int hub_line_read(hubLine* line, const struct sockaddr* from, socklen_t fromLen,
                  const uint8_t* data, size_t len, uint64_t now);

/** Queues a session's packet; hub_line_service() sends it. */
int hub_line_packet(hubLine* line, uint32_t flow, const uint8_t* data, size_t len, uint64_t now);

/** Queues a line of text (no end of line in it). */
int hub_line_text(hubLine* line, const char* text);

/** @return the pipe's number, or -1 */
int64_t hub_line_pipe_open(hubLine* line);

/** Takes everything; how much waits is the caller's business (hub_line_pipe_waits()).
 * @return 0, or -1: this pipe is over */
int hub_line_pipe_write(hubLine* line, int64_t pipe, const uint8_t* data, size_t len, int end);
size_t hub_line_pipe_waits(hubLine* line, int64_t pipe);
void hub_line_pipe_took(hubLine* line, int64_t pipe, size_t len);

#define HUB_PIPE_BROKEN 1
#define HUB_PIPE_UNTAKEN 2 /* it never reached a desktop server */

/** Breaks it off, both directions. No pipe_gone follows.
 * @param why HUB_PIPE_BROKEN or HUB_PIPE_UNTAKEN, for the other side's pipe_gone */
void hub_line_pipe_end(hubLine* line, int64_t pipe, int why);

/** Sends what may go and does what is due. Call it after every read, packet and text, and when
 * hub_line_due() is reached. @return as hub_line_read() */
int hub_line_service(hubLine* line, uint64_t now);
uint64_t hub_line_due(const hubLine* line);

/** Both sides have shown their keys. A device can't tell yet whether the hub lets it in: that is
 * said by the hub's first line of text. */
int hub_line_open(const hubLine* line);
/** It is a browser's. */
int hub_line_web(const hubLine* line);
/** Why a browser was refused, for the hub's log, told once; NULL: nothing (more) to say */
const char* hub_line_web_why(hubLine* line);

/** Does the road carry a session's packets? It is asked by size, never guessed from a packet that
 * did not go. */
int hub_line_fits(const hubLine* line);

/** The other side did not take our key: that is how the line ended. */
int hub_line_refused(const hubLine* line);

/** Where the other side is, as QUIC has checked it. */
void hub_line_remote(const hubLine* line, struct sockaddr_storage* remote);

const char* hub_line_fingerprint(const hubLine* line);
void hub_line_numbers(const hubLine* line, hubNumbers* numbers);
void hub_line_close(hubLine* line, uint64_t now);
void hub_line_free(hubLine* line);

void hub_line_set_user(hubLine* line, void* user);
void* hub_line_user(const hubLine* line);

#endif /* FREERDP_SESSION_HUB_LINE_H */

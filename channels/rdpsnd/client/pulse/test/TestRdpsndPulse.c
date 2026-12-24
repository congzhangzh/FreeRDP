/* The pulse backend against a sound server made of two counters, with a clock of its own: how much
 * sound it keeps queued, and that it loses none while the sound comes in time */

#include <stdio.h>
#include <string.h>

#include <winpr/sysinfo.h>
#include <pulse/pulseaudio.h>

#define BYTES_PER_MS 192
#define MAX_WAVE_MS 50
#define SERVER_SILENCE 7 /* silence as a server sends it, not quite zero */

typedef struct
{
	UINT64 now;     /* microseconds */
	int64_t queue;  /* bytes the server was given */
	int64_t played; /* bytes the device has taken */
	size_t sounds;  /* waves written, as opposed to silence */
	size_t silence; /* bytes of the client's own silence, a long one is written in pieces */
	size_t skips;   /* how often waves were skipped, those in a row count once */
	BOOL skipping;
	BOOL running;    /* the device takes sound */
	BOOL suspended;  /* the device takes nothing, whatever is queued */
	BOOL silent;     /* the server tells no positions, the client's grow old */
	BOOL tellsTimes; /* the client knows the positions */
	UINT32 slower;   /* the device leaves out one of so many milliseconds, 0 for none */
	UINT32 ms;
	UINT64 told; /* when the positions were told last */
	pa_timing_info info;
	BYTE buffer[65536];
} FakeServer;

static FakeServer fake;

#define FAKE(type) ((type*)(void*)&fake)

static void fake_tell(void)
{
	fake.info.read_index = fake.played;
	fake.info.write_index = fake.queue;
	fake.info.playing = fake.running ? 1 : 0;
	fake.told = fake.now;
}

/* what libpulse knows is as old as its last update: when the device starts, and every 1.5 s */
static void fake_run(size_t ms)
{
	for (size_t x = 0; x < ms; x++)
	{
		fake.now += 1000;
		fake.ms++;
		const BOOL lazy = (fake.slower > 0) && ((fake.ms % fake.slower) == 0);
		const BOOL runs = !fake.suspended && (fake.played < fake.queue);
		if (runs && !lazy)
		{
			fake.played += BYTES_PER_MS;
			if (fake.played > fake.queue)
				fake.played = fake.queue;
		}
		const BOOL changed = (runs != fake.running);
		fake.running = runs;
		if (!fake.silent && (changed || (fake.now - fake.told >= 1500000)))
		{
			fake_tell();
		}
	}
}

static UINT64 fake_GetTickCount64NS(void)
{
	return fake.now * 1000;
}

static pa_usec_t fake_timeval_age(const struct timeval* tv)
{
	(void)tv;
	return fake.now - fake.told;
}

static pa_threaded_mainloop* fake_mainloop_new(void)
{
	return FAKE(pa_threaded_mainloop);
}

static int fake_mainloop_start(pa_threaded_mainloop* m)
{
	(void)m;
	return 0;
}

static void fake_mainloop(pa_threaded_mainloop* m)
{
	(void)m;
}

static void fake_mainloop_signal(pa_threaded_mainloop* m, int wait)
{
	(void)m;
	(void)wait;
}

static pa_mainloop_api* fake_mainloop_get_api(pa_threaded_mainloop* m)
{
	(void)m;
	return nullptr;
}

static pa_context* fake_context_new(pa_mainloop_api* api, const char* name)
{
	(void)api;
	(void)name;
	return FAKE(pa_context);
}

static void fake_context_set_state_callback(pa_context* c, pa_context_notify_cb_t cb, void* arg)
{
	(void)c;
	(void)cb;
	(void)arg;
}

static int fake_context_connect(pa_context* c, const char* server, pa_context_flags_t flags,
                                const pa_spawn_api* api)
{
	(void)c;
	(void)server;
	(void)flags;
	(void)api;
	return 0;
}

static void fake_context(pa_context* c)
{
	(void)c;
}

static pa_context_state_t fake_context_get_state(const pa_context* c)
{
	(void)c;
	return PA_CONTEXT_READY;
}

static pa_operation* fake_context_get_sink_info(pa_context* c, uint32_t idx, pa_sink_info_cb_t cb,
                                                void* arg)
{
	(void)c;
	(void)idx;
	(void)cb;
	(void)arg;
	return nullptr;
}

static pa_operation* fake_context_set_volume(pa_context* c, uint32_t idx, const pa_cvolume* volume,
                                             pa_context_success_cb_t cb, void* arg)
{
	(void)c;
	(void)idx;
	(void)volume;
	(void)cb;
	(void)arg;
	return nullptr;
}

static pa_operation_state_t fake_operation_get_state(const pa_operation* o)
{
	(void)o;
	return PA_OPERATION_DONE;
}

static void fake_operation_unref(pa_operation* o)
{
	(void)o;
}

static pa_stream* fake_stream_new(pa_context* c, const char* name, const pa_sample_spec* ss,
                                  const pa_channel_map* map)
{
	(void)c;
	(void)name;
	(void)ss;
	(void)map;
	return FAKE(pa_stream);
}

static void fake_stream_set_state_callback(pa_stream* s, pa_stream_notify_cb_t cb, void* arg)
{
	(void)s;
	(void)cb;
	(void)arg;
}

static void fake_stream_set_write_callback(pa_stream* s, pa_stream_request_cb_t cb, void* arg)
{
	(void)s;
	(void)cb;
	(void)arg;
}

static int fake_stream_connect(pa_stream* s, const char* dev, const pa_buffer_attr* attr,
                               pa_stream_flags_t flags, const pa_cvolume* volume, pa_stream* sync)
{
	(void)s;
	(void)dev;
	(void)attr;
	(void)flags;
	(void)volume;
	(void)sync;
	return 0;
}

static int fake_stream_disconnect(pa_stream* s)
{
	(void)s;
	return 0;
}

static void fake_stream_unref(pa_stream* s)
{
	(void)s;
}

static pa_stream_state_t fake_stream_get_state(const pa_stream* s)
{
	(void)s;
	return PA_STREAM_READY;
}

static uint32_t fake_stream_get_index(const pa_stream* s)
{
	(void)s;
	return 1;
}

static pa_operation* fake_stream_drain(pa_stream* s, pa_stream_success_cb_t cb, void* arg)
{
	(void)s;
	(void)cb;
	(void)arg;
	return nullptr;
}

static int fake_stream_begin_write(pa_stream* s, void** data, size_t* size)
{
	(void)s;
	*data = fake.buffer;
	*size = sizeof(fake.buffer);
	return 0;
}

static int fake_stream_cancel_write(pa_stream* s)
{
	(void)s;
	return 0;
}

static int fake_stream_write(pa_stream* s, const void* data, size_t size, pa_free_cb_t cb,
                             int64_t offset, pa_seek_mode_t seek)
{
	(void)s;
	(void)cb;
	(void)offset;
	(void)seek;
	const BYTE* bytes = data;
	if (bytes[0] != 0)
		fake.sounds++;
	else if ((size < 3) || (bytes[2] != SERVER_SILENCE))
		fake.silence += size;
	fake.queue += (int64_t)size;
	fake.info.write_index += (int64_t)size; /* as libpulse does, without asking the server */
	return 0;
}

static const pa_timing_info* fake_stream_get_timing_info(pa_stream* s)
{
	(void)s;
	return fake.tellsTimes ? &fake.info : nullptr;
}

static int fake_stream_get_latency(pa_stream* s, pa_usec_t* usec, int* negative)
{
	(void)s;
	*usec = 1000ull * (UINT64)(fake.queue - fake.played) / BYTES_PER_MS;
	*negative = 0;
	return 0;
}

#define winpr_GetTickCount64NS fake_GetTickCount64NS
#define pa_timeval_age fake_timeval_age
#define pa_threaded_mainloop_new fake_mainloop_new
#define pa_threaded_mainloop_start fake_mainloop_start
#define pa_threaded_mainloop_stop fake_mainloop
#define pa_threaded_mainloop_free fake_mainloop
#define pa_threaded_mainloop_lock fake_mainloop
#define pa_threaded_mainloop_unlock fake_mainloop
#define pa_threaded_mainloop_wait fake_mainloop
#define pa_threaded_mainloop_signal fake_mainloop_signal
#define pa_threaded_mainloop_get_api fake_mainloop_get_api
#undef pa_context_new
#define pa_context_new fake_context_new
#define pa_context_set_state_callback fake_context_set_state_callback
#define pa_context_connect fake_context_connect
#define pa_context_disconnect fake_context
#define pa_context_unref fake_context
#define pa_context_get_state fake_context_get_state
#define pa_context_get_sink_info_by_index fake_context_get_sink_info
#define pa_context_set_sink_input_volume fake_context_set_volume
#define pa_operation_get_state fake_operation_get_state
#define pa_operation_unref fake_operation_unref
#undef pa_stream_new
#define pa_stream_new fake_stream_new
#define pa_stream_set_state_callback fake_stream_set_state_callback
#define pa_stream_set_write_callback fake_stream_set_write_callback
#define pa_stream_connect_playback fake_stream_connect
#define pa_stream_disconnect fake_stream_disconnect
#define pa_stream_unref fake_stream_unref
#define pa_stream_get_state fake_stream_get_state
#define pa_stream_get_index fake_stream_get_index
#define pa_stream_drain fake_stream_drain
#define pa_stream_begin_write fake_stream_begin_write
#define pa_stream_cancel_write fake_stream_cancel_write
#define pa_stream_write fake_stream_write
#define pa_stream_get_timing_info fake_stream_get_timing_info
#define pa_stream_get_latency fake_stream_get_latency

#include "../rdpsnd_pulse.c"

/* named here, not taken from the backend: 100 ms without /sound:latency, 200 ms on top */
#define DEFAULT_LATENCY_MS 100
#define SLACK_MS 200

static rdpsndDevicePlugin* device;
static BOOL told; /* Play returned the real delay, each time */
static size_t wave_ms = 20;

static void register_device(rdpsndPlugin* rdpsnd, rdpsndDevicePlugin* plugin)
{
	(void)rdpsnd;
	device = plugin;
}

static size_t queued_ms(void)
{
	return (size_t)(fake.queue - fake.played) / BYTES_PER_MS;
}

static void feed(size_t waves)
{
	static BYTE wave[MAX_WAVE_MS * BYTES_PER_MS];
	const size_t size = wave_ms * BYTES_PER_MS;
	memset(wave, 1, sizeof(wave));
	for (size_t x = 0; x < waves; x++)
	{
		const size_t sounds = fake.sounds;
		if (device->Play(device, wave, size) != queued_ms())
			told = FALSE;
		const BOOL skipped = (fake.sounds == sounds);
		if (skipped && !fake.skipping)
			fake.skips++;
		fake.skipping = skipped;
	}
}

#define CHECK(what)                                                                         \
	do                                                                                      \
	{                                                                                       \
		if (!(what))                                                                        \
		{                                                                                   \
			(void)fprintf(                                                                  \
			    stderr,                                                                     \
			    "line %d, latency %u, waves of %zu ms, positions %s: %s (%zu ms queued)\n", \
			    __LINE__, (unsigned)latency, wave_ms, times ? "known" : "not known", #what, \
			    queued_ms());                                                               \
			return FALSE;                                                                   \
		}                                                                                   \
	} while (0)

static const AUDIO_FORMAT format = { .wFormatTag = WAVE_FORMAT_PCM,
	                                 .nChannels = 2,
	                                 .nSamplesPerSec = 48000,
	                                 .nAvgBytesPerSec = 1000 * BYTES_PER_MS,
	                                 .nBlockAlign = 4,
	                                 .wBitsPerSample = 16 };

static void feed_silence(void)
{
	static BYTE wave[MAX_WAVE_MS * BYTES_PER_MS];
	for (size_t x = 0; x < sizeof(wave); x += 4)
		wave[x + 2] = SERVER_SILENCE;
	(void)device->Play(device, wave, wave_ms * BYTES_PER_MS);
}

typedef struct
{
	size_t wake;   /* ms the device takes nothing */
	size_t before; /* ms of silence the server sends in front, while the device is asleep already */
	size_t sound;  /* ms */
	BOOL silence;  /* the server sends silence behind it, else nothing */
	BOOL again;    /* not a new stream: it was used, then nothing came for a minute */
	BOOL old;      /* the positions are as old as they can be */
} ASLEEP;

/* The device is asleep when the sound starts and takes nothing for a while. A sound of up to 3 s is
 * played whole, late. A longer one is skipped once, not in its first 3 s and by no more than it is
 * late, and is in time from its 5th second on. A sound that is not late is not skipped at all. The
 * sound after it is in time and whole. */
static BOOL test_asleep(UINT32 latency, const ASLEEP* c)
{
	const BOOL times = TRUE;
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;
	const size_t wake = c->wake;
	const size_t blind = c->old ? 1500 : 0; /* after the device woke up */
	/* awake, or the silence in front was all it took */
	const BOOL inTime = (wake == 0) || (c->before >= 2 * wake + blind);

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	CHECK(device->Open(device, &format, latency));
	if (c->again)
	{
		for (size_t x = 0; x < 5000 / wave_ms; x++)
		{
			feed(1);
			fake_run(wave_ms);
		}
		fake_run(60000);
	}
	CHECK(queued_ms() == 0);

	fake.suspended = (wake > 0);
	if (c->old)
	{
		fake.silent = TRUE;
		fake.info.playing = 1; /* the last the client heard: it plays */
		fake.told = fake.now;
	}

	const size_t sounds = fake.sounds;
	const size_t silence = fake.silence;
	size_t most = 0;
	size_t late = 0; /* when the skip began */
	for (size_t ms = 0; ms < c->before + c->sound + 10000; ms += wave_ms)
	{
		if (ms >= wake)
			fake.suspended = FALSE;
		if (ms >= wake + blind)
			fake.silent = FALSE;
		if (ms < c->before)
			feed_silence();
		else if (ms < c->before + c->sound)
		{
			const size_t since = ms - c->before;
			feed(1);
			if ((fake.skips > 0) && (late == 0))
			{
				CHECK(queued_ms() > ahead);
				late = queued_ms() - ahead;
			}
			/* only in front of the first wave, it never runs dry after that */
			CHECK(fake.silence == silence + ahead * BYTES_PER_MS);
			if (since < 3000)
				CHECK(fake.skips == 0);
			if (inTime)
			{
				CHECK(fake.skips == 0);
				CHECK(queued_ms() <= ahead + 2 * wave_ms);
			}
			if (since >= 5000)
			{
				CHECK(!fake.skipping);
				CHECK(queued_ms() <= ahead + 2 * wave_ms);
			}
		}
		else if (c->silence)
			feed_silence();
		if (queued_ms() > most)
			most = queued_ms();
		fake_run(wave_ms);
	}
	if ((wake > 1000) && (c->before < wake) && (c->before + c->sound >= wake))
		CHECK(most > ahead + SLACK_MS); /* the device was asleep */
	CHECK(most <= ahead + wake + 2 * wave_ms);
	CHECK(fake.skips <= 1);
	const size_t lost = c->sound / wave_ms - (fake.sounds - sounds);
	if ((c->sound <= 3000) || inTime)
		CHECK(lost == 0);
	else if (c->before == 0)
		CHECK((fake.skips == 1) && (lost > 0));
	CHECK(lost * wave_ms <= late + 2 * wave_ms);

	/* the next one */
	const size_t next = fake.sounds;
	for (size_t x = 0; x < 1000 / wave_ms; x++)
	{
		feed(1);
		CHECK(queued_ms() <= ahead + 2 * wave_ms);
		fake_run(wave_ms);
	}
	CHECK(fake.sounds == next + 1000 / wave_ms);

	for (size_t x = 0; x < 5000 / wave_ms; x++)
	{
		feed(1);
		fake_run(wave_ms);
	}
	const size_t skips = fake.skips;

	/* a network stall shorter than what is queued: all of it is played */
	const size_t brief = ahead / (2 * wave_ms);
	const size_t whole = fake.sounds;
	fake_run(brief * wave_ms);
	CHECK(queued_ms() > 0);
	feed(brief);
	CHECK((fake.skips == skips) && (fake.sounds == whole + brief));
	CHECK(queued_ms() <= ahead + 2 * wave_ms);

	/* a long one in the middle of a sound: skipped once, then in time */
	fake_run(9000);
	for (size_t x = 0; x < 9000 / wave_ms; x++)
	{
		feed(1);
		CHECK(queued_ms() <= ahead + SLACK_MS + 2 * wave_ms);
	}
	for (size_t x = 0; x < 10000 / wave_ms; x++)
	{
		fake_run(wave_ms);
		feed(1);
		if (x > SLACK_MS / wave_ms + 3)
			CHECK(queued_ms() <= ahead + 2 * wave_ms);
	}
	CHECK(fake.skips == skips + 1);

	device->Close(device);
	return TRUE;
}

/* two tones with a pause, on a device that is asleep: the pause is part of it, it is not skipped */
static BOOL test_pause_asleep(UINT32 latency)
{
	const BOOL times = TRUE;
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	CHECK(device->Open(device, &format, latency));

	fake.suspended = TRUE;
	for (size_t ms = 0; ms < 1000; ms += wave_ms)
	{
		if ((ms < 300) || (ms >= 700))
			feed(1);
		else
			feed_silence();
		fake_run(wave_ms);
	}
	CHECK(queued_ms() >= ahead + 1000);

	device->Close(device);
	return TRUE;
}

/* speech, phrases of 2 s with pauses of 0.6 s, on a device that is asleep: it is one long sound */
static BOOL test_speech_asleep(UINT32 latency)
{
	const BOOL times = TRUE;
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	CHECK(device->Open(device, &format, latency));

	fake.suspended = TRUE;
	for (size_t ms = 0; ms < 20000; ms += wave_ms)
	{
		if (ms >= 1400)
			fake.suspended = FALSE;
		if ((ms % 2600) < 2000)
			feed(1);
		else
			feed_silence();
		if (ms < 3000)
			CHECK(fake.skips == 0);
		if (ms >= 6000)
			CHECK(queued_ms() <= ahead + 2 * wave_ms);
		fake_run(wave_ms);
	}
	CHECK(fake.skips <= 1);

	device->Close(device);
	return TRUE;
}

/* a device that woke up late and has a slow clock: caught up with once, not again at once */
static BOOL test_slow_asleep(UINT32 latency)
{
	const BOOL times = TRUE;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	CHECK(device->Open(device, &format, latency));

	fake.suspended = TRUE;
	fake.slower = 50;
	for (size_t ms = 0; ms < 8000; ms += wave_ms)
	{
		if (ms >= 250)
			fake.suspended = FALSE;
		feed(1);
		fake_run(wave_ms);
	}
	CHECK(fake.skips == 1);

	device->Close(device);
	return TRUE;
}

/* a tone that comes while silence is being skipped, after a network stall: none of it is lost */
static BOOL test_tone_after_stall(UINT32 latency)
{
	const BOOL times = TRUE;
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	CHECK(device->Open(device, &format, latency));
	for (size_t x = 0; x < 5000 / wave_ms; x++)
	{
		feed_silence();
		fake_run(wave_ms);
	}

	for (size_t after = 0; after <= 300; after += wave_ms)
	{
		fake_run(3000);
		for (size_t x = 0; x < 3000 / wave_ms; x++)
			feed_silence();
		CHECK(queued_ms() <= ahead + SLACK_MS + 2 * wave_ms);
		for (size_t x = 0; x < after; x += wave_ms)
		{
			fake_run(wave_ms);
			feed_silence();
		}

		const size_t sounds = fake.sounds;
		for (size_t x = 0; x < 1000 / wave_ms; x++)
		{
			fake_run(wave_ms);
			feed(1);
		}
		CHECK(fake.sounds == sounds + 1000 / wave_ms);
		for (size_t x = 0; x < 2000 / wave_ms; x++)
		{
			fake_run(wave_ms);
			feed_silence();
		}
	}

	device->Close(device);
	return TRUE;
}

static BOOL test_all_asleep(UINT32 latency)
{
	const size_t wakes[] = { 1400, 250, 0 };
	const size_t sounds[] = { 200, 1000, 3000, 20000 };
	const size_t before[] = { 0, 500, 1000, 5000 };
	BOOL rc = TRUE;
	for (size_t w = 0; w < ARRAYSIZE(wakes); w++)
	{
		for (size_t s = 0; s < ARRAYSIZE(sounds); s++)
		{
			for (size_t b = 0; b < ARRAYSIZE(before); b++)
			{
				for (size_t x = 0; x < 8; x++)
				{
					const ASLEEP c = { .wake = wakes[w],
						               .before = before[b],
						               .sound = sounds[s],
						               .silence = (x & 1) != 0,
						               .again = (x & 2) != 0,
						               .old = (x & 4) != 0 };
					if (test_asleep(latency, &c))
						continue;
					(void)fprintf(stderr,
					              "  asleep for %zu ms, sound of %zu ms after %zu ms of silence, "
					              "silence behind it %d, again %d, old %d\n",
					              c.wake, c.sound, c.before, c.silence, c.again, c.old);
					rc = FALSE;
				}
			}
		}
	}
	return rc;
}

static BOOL test_latency(UINT32 latency, BOOL times)
{
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;
	/* one wave is still taken at the limit, and the limit leaves room for one */
	const size_t most = ahead + SLACK_MS + 2 * wave_ms;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	told = TRUE;
	CHECK(device->Open(device, &format, latency));

	/* it starts with silence */
	feed(1);
	CHECK(fake.silence == ahead * BYTES_PER_MS);
	CHECK(queued_ms() == ahead + wave_ms);

	/* sound in time, one wave after the other: all of it is played */
	size_t fed = 1;
	for (size_t x = 0; x < 500; x++, fed++)
	{
		fake_run(wave_ms);
		feed(1);
	}
	CHECK(fake.sounds == fed);
	CHECK(fake.silence == ahead * BYTES_PER_MS);

	/* jitter: nothing for 200 ms, then what is missing at once. All of it is played */
	const size_t late = 200 / wave_ms;
	for (size_t x = 0; x < 50; x++, fed += late)
	{
		fake_run(late * wave_ms);
		feed(late);
		CHECK(queued_ms() <= most);
	}
	CHECK(fake.sounds == fed);

	CHECK(fake.skips == 0);

	/* the sound that a stalled network delivers at once, three times, the last one right after
	 * the one before: most of it is skipped, in one piece */
	const size_t stalls[] = { 9000, 15000, 3000 };
	for (size_t s = 0; s < ARRAYSIZE(stalls); s++)
	{
		const size_t skips = fake.skips;
		fake_run(stalls[s]);
		CHECK(queued_ms() == 0);
		size_t silence = fake.silence;
		for (size_t x = 0; x < stalls[s] / wave_ms; x++)
		{
			feed(1);
			CHECK(queued_ms() <= most);
		}
		CHECK(queued_ms() > ahead + SLACK_MS);
		CHECK(fake.skips == skips + 1);
		CHECK(fake.silence == silence + ahead * BYTES_PER_MS);
		silence = fake.silence;

		/* then sound comes in time again: skipped until no more than the latency is queued */
		for (size_t x = 0; x < (s == 1 ? 2 : (SLACK_MS / wave_ms + 3)); x++)
		{
			fake_run(wave_ms);
			feed(1);
			CHECK(queued_ms() >= ahead);
		}
		CHECK(fake.skips == skips + 1);
		CHECK(fake.silence == silence);
		if (s == 1)
		{
			CHECK(fake.skipping); /* the next stall comes in the middle of it */
			continue;
		}
		CHECK(queued_ms() <= ahead + 2 * wave_ms);

		/* and nothing in the 20 s after it: not late, no wave skipped, no silence */
		fed = fake.sounds;
		for (size_t x = 0; x < 20000 / wave_ms; x++, fed++)
		{
			fake_run(wave_ms);
			feed(1);
			CHECK(queued_ms() >= ahead);
			CHECK(queued_ms() <= ahead + 2 * wave_ms);
		}
		CHECK(fake.sounds == fed);
		CHECK(fake.silence == silence);

		/* small jitter does not reach the limit again */
		for (size_t x = 0; x < 100; x++, fed += 2)
		{
			fake_run(2ull * wave_ms);
			feed(2);
		}
		CHECK(fake.sounds == fed);
	}

	/* only the positions tell that the device itself stood still, or that its clock is slow */
	if (times)
	{
		fake.suspended = TRUE;
		for (size_t x = 0; x < 3000 / wave_ms; x++)
		{
			fake_run(wave_ms);
			feed(1);
			CHECK(queued_ms() <= most);
		}
		fake.suspended = FALSE;

		fake.slower = 100;
		for (size_t x = 0; x < 60000 / wave_ms; x++)
		{
			fake_run(wave_ms);
			feed(1);
			CHECK(queued_ms() <= most + wave_ms);
		}
		fake.slower = 0;
	}

	/* a device that ran dry starts with silence again */
	fake_run(2ull * most);
	CHECK(queued_ms() == 0);
	const size_t silence = fake.silence;
	feed(1);
	CHECK(fake.silence == silence + ahead * BYTES_PER_MS);
	CHECK(queued_ms() == ahead + wave_ms);

	CHECK(told);

	device->Close(device);
	return TRUE;
}

int TestRdpsndPulse(int argc, char* argv[])
{
	(void)argc;
	(void)argv;

	const ADDIN_ARGV args = WINPR_C_ARRAY_INIT;
	FREERDP_RDPSND_DEVICE_ENTRY_POINTS entry = WINPR_C_ARRAY_INIT;
	entry.pRegisterRdpsndDevice = register_device;
	entry.args = &args;
	if ((pulse_freerdp_rdpsnd_client_subsystem_entry(&entry) != CHANNEL_RC_OK) || !device)
		return -1;

	const size_t waves[] = { 20, MAX_WAVE_MS };
	const UINT32 latencies[] = { 0, 40, 500 };
	BOOL rc = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(waves) * ARRAYSIZE(latencies); x++)
	{
		const UINT32 latency = latencies[x % ARRAYSIZE(latencies)];
		wave_ms = waves[x / ARRAYSIZE(latencies)];
		if (!test_latency(latency, TRUE))
			rc = FALSE;
		if (!test_latency(latency, FALSE))
			rc = FALSE;
		if (!test_all_asleep(latency))
			rc = FALSE;
		if (!test_tone_after_stall(latency))
			rc = FALSE;
		if (!test_pause_asleep(latency))
			rc = FALSE;
		if (!test_speech_asleep(latency))
			rc = FALSE;
		if (!test_slow_asleep(latency))
			rc = FALSE;
	}
	device->Free(device);
	return rc ? 0 : -1;
}

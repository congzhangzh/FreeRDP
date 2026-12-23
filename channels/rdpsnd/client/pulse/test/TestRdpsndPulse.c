/* The pulse backend against a sound server made of two counters, with a clock of its own: how much
 * sound it keeps queued, and that it loses none while the sound comes in time */

#include <stdio.h>
#include <string.h>

#include <winpr/sysinfo.h>
#include <pulse/pulseaudio.h>

#define BYTES_PER_MS 192
#define WAVE_MS 20
#define WAVE_BYTES (WAVE_MS * BYTES_PER_MS)

typedef struct
{
	UINT64 now;      /* microseconds */
	int64_t queue;   /* bytes the server was given */
	int64_t played;  /* bytes the device has taken */
	size_t sounds;   /* waves written, as opposed to silence */
	size_t silence;  /* bytes of silence, a long one is written in pieces */
	BOOL running;    /* the device takes sound */
	BOOL suspended;  /* the device takes nothing, whatever is queued */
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
		if ((runs != fake.running) || (fake.now - fake.told >= 1500000))
		{
			fake.running = runs;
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
	if (*(const BYTE*)data == 0)
		fake.silence += size;
	else
		fake.sounds++;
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
	static BYTE wave[WAVE_BYTES];
	memset(wave, 1, sizeof(wave));
	for (size_t x = 0; x < waves; x++)
	{
		if (device->Play(device, wave, sizeof(wave)) != queued_ms())
			told = FALSE;
	}
}

#define CHECK(what)                                                                          \
	do                                                                                       \
	{                                                                                        \
		if (!(what))                                                                         \
		{                                                                                    \
			(void)fprintf(stderr, "line %d, latency %u, positions %s: %s (%zu ms queued)\n", \
			              __LINE__, (unsigned)latency, times ? "known" : "not known", #what, \
			              queued_ms());                                                      \
			return FALSE;                                                                    \
		}                                                                                    \
	} while (0)

static BOOL test_latency(UINT32 latency, BOOL times)
{
	const AUDIO_FORMAT format = { .wFormatTag = WAVE_FORMAT_PCM,
		                          .nChannels = 2,
		                          .nSamplesPerSec = 48000,
		                          .nAvgBytesPerSec = 1000 * BYTES_PER_MS,
		                          .nBlockAlign = 4,
		                          .wBitsPerSample = 16 };
	const size_t ahead = (latency > 0) ? latency : DEFAULT_LATENCY_MS;
	/* one wave is still taken at the limit, and the limit leaves room for one */
	const size_t most = ahead + SLACK_MS + 2 * WAVE_MS;

	memset(&fake, 0, sizeof(fake));
	fake.now = 1000000;
	fake.tellsTimes = times;
	fake_tell();
	told = TRUE;
	CHECK(device->Open(device, &format, latency));

	/* it starts with silence */
	feed(1);
	CHECK(fake.silence == ahead * BYTES_PER_MS);
	CHECK(queued_ms() == ahead + WAVE_MS);

	/* sound in time, one wave after the other: all of it is played */
	size_t fed = 1;
	for (size_t x = 0; x < 500; x++, fed++)
	{
		fake_run(WAVE_MS);
		feed(1);
	}
	CHECK(fake.sounds == fed);
	CHECK(fake.silence == ahead * BYTES_PER_MS);

	/* jitter: nothing for 200 ms, then what is missing at once. All of it is played */
	for (size_t x = 0; x < 50; x++, fed += 10)
	{
		fake_run(10ull * WAVE_MS);
		feed(10);
		CHECK(queued_ms() <= most);
	}
	CHECK(fake.sounds == fed);

	/* the 9 s of sound that a stalled network delivers at once: most of it is skipped */
	fake_run(9000);
	CHECK(queued_ms() == 0);
	for (size_t x = 0; x < 9000 / WAVE_MS; x++)
	{
		feed(1);
		CHECK(queued_ms() <= most);
	}
	CHECK(queued_ms() > ahead + SLACK_MS);

	/* then sound comes in time again: it is not late, and no more of it is skipped */
	fed = fake.sounds;
	for (size_t x = 0; x < 500; x++, fed++)
	{
		fake_run(WAVE_MS);
		feed(1);
		CHECK(queued_ms() <= most);
	}
	CHECK(fake.sounds == fed);

	/* only the positions tell that the device itself stood still, or that its clock is slow */
	if (times)
	{
		fake.suspended = TRUE;
		for (size_t x = 0; x < 3000 / WAVE_MS; x++)
		{
			fake_run(WAVE_MS);
			feed(1);
			CHECK(queued_ms() <= most);
		}
		fake.suspended = FALSE;

		fake.slower = 100;
		for (size_t x = 0; x < 60000 / WAVE_MS; x++)
		{
			fake_run(WAVE_MS);
			feed(1);
			CHECK(queued_ms() <= most + WAVE_MS);
		}
		fake.slower = 0;
	}

	/* a device that ran dry starts with silence again */
	fake_run(2ull * most);
	CHECK(queued_ms() == 0);
	const size_t silence = fake.silence;
	feed(1);
	CHECK(fake.silence == silence + ahead * BYTES_PER_MS);
	CHECK(queued_ms() == ahead + WAVE_MS);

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

	const UINT32 latencies[] = { 0, 40, 500 };
	BOOL rc = TRUE;
	for (size_t x = 0; x < ARRAYSIZE(latencies); x++)
	{
		if (!test_latency(latencies[x], TRUE))
			rc = FALSE;
		if (!test_latency(latencies[x], FALSE))
			rc = FALSE;
	}
	device->Free(device);
	return rc ? 0 : -1;
}

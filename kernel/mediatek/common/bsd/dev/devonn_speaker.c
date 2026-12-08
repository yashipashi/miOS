/*
 * The devonn (moto g power 5G 2023, MT6855) loudspeaker behind /dev/mapple-audio (bsd/dev/mapple_audio.c).
 *
 * iOS's "Speaker" (MappleAudio.driver, mapple/userland/audio) -> /dev/mapple-audio -> this file's sink ring -> the
 * speaker guard (bsd/dev/speaker_guard.c) -> memif DL1's ring in the audio SRAM -> O0/O1 -> I2S3 -> the AW88394 at
 * I2C9 0x34 (channel 1, the bottom speaker, right slot). The AFE and amplifier half is MTKReceiverAmp
 * (iokit/Kernel/arm/MTKDevonnReceiver.inc), which shares I2S3 with the earpiece and the modem's voice path; a call
 * always takes it back (mt6855_receiver_route closes playback first).
 *
 * DL1 opens with the first sound, the amplifier comes up in Motorola's DSP-bypass preset at mp_spk_below under it,
 * and both go down after 3 s of silence. The amplifier's DSP (Awinic's speaker protection) is not loaded, so the guard
 * holds the level as it does on the realme 8i. The amplifier takes the right slot only: both slots get the mono mix.
 *
 * Boot-args:
 *   mp_spk        0 off; 1 the test tone only; 2 (default) the tone if mp_spk_tone > 0, then iOS plays
 *   mp_spk_below  eighths of a dB under the factory preset's level (default 96 = 12 dB; at least 0, at most 60 dB)
 *   mp_spk_gain   the guard's gain, eighths of a dB (default 0, at most 12 dB)
 *   mp_spk_tone   seconds of a 1 kHz tone 6 dB under full scale, 20 s after the driver starts (default 0)
 */
#if defined(ARM64_BOARD_CONFIG_MT6781)
#include <stdbool.h>
#include <stdint.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <sys/errno.h>
#include <sys/systm.h>
#include <sys/mapple_audio.h>

extern kern_return_t thread_terminate(thread_t thread);
extern int mt6855_speaker_open(volatile uint32_t **ring, uint32_t *bytes);     /* MTKDevonnReceiver.inc */
extern uint32_t mt6855_speaker_position(void);
extern int mt6855_speaker_amp(bool on, unsigned below, bool earpiece);
extern void mt6855_speaker_close(void);
extern void mt6855_speaker_status(char *out, size_t size);
void mt6855_speaker_start(void);

#define RING_FRAMES     8192            /* 170 ms between /dev/mapple-audio and DL1 */
#define AHEAD           8192            /* bytes kept queued in DL1's ring: 43 ms */
#define CHUNK           512

static uint32_t mode = 2, below = 96, gain, tone_secs;
static int16_t ring[2 * RING_FRAMES];
static uint32_t ring_head, ring_tail;   /* frames; head: the sink's, tail: the feeder's */
static volatile uint32_t *dl;
static uint32_t dl_bytes, dl_write, underruns, dropped;
static uint64_t last_sound, second;
static bool primed, amp_on, earpiece;

static void
ms(uint32_t n)
{
	delay_for_interval(n, NSEC_PER_MSEC);
}

/* /dev/mapple-audio's sink (the writer's real-time thread, must not wait): into the ring, what fits. */
static uint32_t
sink(const int16_t *frames, uint32_t count)
{
	uint32_t head = ring_head, room = RING_FRAMES - (head - __atomic_load_n(&ring_tail, __ATOMIC_ACQUIRE));
	uint32_t n = count < room ? count : room;

	for (uint32_t i = 0; i < n; i++) {
		uint32_t at = (head + i) % RING_FRAMES;

		ring[2 * at] = frames[2 * i];
		ring[2 * at + 1] = frames[2 * i + 1];
	}
	__atomic_store_n(&ring_head, head + n, __ATOMIC_RELEASE);
	if (n < count) {
		__atomic_add_fetch(&dropped, count - n, __ATOMIC_RELAXED);
	}
	return n;
}

/* Whether the ring holds anything but silence; without taking it. */
static bool
ring_has_sound(void)
{
	uint32_t tail = ring_tail, head = __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE);

	for (uint32_t f = tail; f != head; f++) {
		uint32_t at = f % RING_FRAMES;

		if (ring[2 * at] != 0 || ring[2 * at + 1] != 0) {
			return true;
		}
	}
	return false;
}

static void
ring_discard(void)
{
	__atomic_store_n(&ring_tail, __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
}

static const int16_t sine[48] = {       /* 1 kHz at 48 kHz, 6 dB under full scale */
	0, 2139, 4240, 6270, 8192, 9974, 11585, 12998, 14189, 15137, 15826, 16244, 16384, 16244, 15826, 15137,
	14189, 12998, 11585, 9974, 8192, 6270, 4240, 2139, 0, -2139, -4240, -6270, -8192, -9974, -11585, -12998,
	-14189, -15137, -15826, -16244, -16384, -16244, -15826, -15137, -14189, -12998, -11585, -9974, -8192, -6270, -4240, -2139,
};
static uint32_t sine_at;

/* `n' frames, the mono mix in both slots, from the tone or from iOS (silence where there is none); true if any sound */
static bool
take(int16_t *frames, uint32_t n, bool tone)
{
	bool sound = false;

	if (tone) {
		for (uint32_t i = 0; i < n; i++, sine_at = (sine_at + 1) % 48) {
			frames[2 * i] = frames[2 * i + 1] = sine[sine_at];
		}
		return true;
	}
	uint32_t tail = ring_tail, have = __atomic_load_n(&ring_head, __ATOMIC_ACQUIRE) - tail, got = have < n ? have : n;

	for (uint32_t i = 0; i < got; i++) {
		uint32_t at = (tail + i) % RING_FRAMES;
		int16_t m = (int16_t)(((int32_t)ring[2 * at] + ring[2 * at + 1]) / 2);

		frames[2 * i] = frames[2 * i + 1] = m;
		sound |= m != 0;
	}
	__atomic_store_n(&ring_tail, tail + got, __ATOMIC_RELEASE);
	for (uint32_t i = 2 * got; i < 2 * n; i++) {
		frames[i] = 0;
	}
	return sound;
}

/* One round: DL1's ring topped up to AHEAD bytes. False if the voice path has taken DL1 away. */
static bool
feed(bool tone)
{
	static int16_t frames[2 * CHUNK];
	uint32_t pos = mt6855_speaker_position(), darwin = 0, gen;
	bool muted = false;

	if (pos == UINT32_MAX) {
		return false;
	}
	uint32_t queued = (dl_write - pos + dl_bytes) % dl_bytes;

	if (!primed) {
		dl_write = (pos + 1024) % dl_bytes;
		queued = 1024;
		primed = true;
	} else if (queued > AHEAD + 4096) {    /* the hardware has passed what was written */
		underruns++;
		dl_write = (pos + 1024) % dl_bytes;
		queued = 1024;
	}
	(void)mapple_audio_volume(&darwin, &muted, &gen);
	uint64_t factor = tone ? (uint64_t)1 << 30 : speaker_guard_amplitude(darwin);

	for (uint32_t left = queued < AHEAD ? (AHEAD - queued) / 4 : 0; left > 0;) {
		uint32_t n = left < CHUNK ? left : CHUNK;

		if (take(frames, n, tone) && !muted) {
			last_sound = mach_absolute_time();
		}
		for (uint32_t i = 0; i < 2 * n; i++) {
			frames[i] = muted ? 0 : (int16_t)((int64_t)frames[i] * (int64_t)factor >> 30);
		}
		speaker_guard_process(frames, n);
		for (uint32_t i = 0; i < n; i++) {
			dl[dl_write / 4] = (uint16_t)frames[2 * i] | (uint32_t)(uint16_t)frames[2 * i + 1] << 16;
			dl_write = (dl_write + 4) % dl_bytes;
		}
		left -= n;
	}
	return true;
}

static void
report(const char *when)
{
	struct speaker_guard_report r;
	char status[400];

	speaker_guard_take_report(&r);
	printf("speaker: %s: %u underruns, %u frames dropped at the sink; guard: peak in %u out %u, %u frames limited\n",
	    when, underruns, __atomic_load_n(&dropped, __ATOMIC_RELAXED), r.peak_in, r.peak_out, r.limited_frames);
	mt6855_speaker_status(status, sizeof(status));
	printf("%s", status);
}

/*
 * DL1 open (its ring silent) and an amplifier up behind it; the amplifier's start takes tens of ms. iOS's receiver
 * route (MAPPLE_AUDIO_SET_ROUTE from the plug-in) plays on the earpiece, everything else on the loudspeaker.
 */
static int
up(bool on_earpiece)
{
	int error = mt6855_speaker_open(&dl, &dl_bytes);

	if (error == 0) {
		primed = false;
		error = mt6855_speaker_amp(true, below, on_earpiece);
		if (error != 0) {
			mt6855_speaker_close();
		}
	}
	amp_on = error == 0;
	earpiece = on_earpiece;
	speaker_guard_attenuation(amp_on ? below : SPEAKER_GUARD_SILENT);
	return error;
}

static void
down(const char *why)
{
	if (amp_on) {
		report(why);
	}
	mt6855_speaker_close();
	amp_on = false;
	speaker_guard_attenuation(SPEAKER_GUARD_SILENT);
}

static void
tone_test(void)
{
	int error;

	ms(20000);
	error = up(false);
	printf("speaker: test tone, %u s at %u.%u dB under the preset: %s (%d)\n", tone_secs, below / 8, below % 8 * 10 / 8,
	    error ? "not started" : "playing", error);
	if (error) {
		return;
	}
	uint64_t end = mach_absolute_time() + tone_secs * second, next = mach_absolute_time() + second;

	while (mach_absolute_time() < end && feed(true)) {
		if (mach_absolute_time() >= next) {
			next += second;
			report("test tone");
		}
		ms(5);
	}
	down("test tone done");
}

static void
speaker_thread(__unused void *arg, __unused wait_result_t w)
{
	uint64_t retry = 0;
	unsigned failures = 0;
	bool open = false, said_busy = false;

	nanoseconds_to_absolutetime(NSEC_PER_SEC, &second);
	speaker_guard_configure(true, gain);
	speaker_guard_attenuation(SPEAKER_GUARD_SILENT);
	if (tone_secs > 0) {
		tone_test();
	}
	if (mode < 2) {
		printf("speaker: mp_spk=%u: iOS does not play on the loudspeaker\n", mode);
		thread_terminate(current_thread());
	}
	mapple_audio_set_sink("the loudspeaker", sink);
	for (;; ms(5)) {
		uint64_t now = mach_absolute_time();

		if (!open) {
			if (!ring_has_sound()) {
				ring_discard();
				continue;
			}
			if (now < retry || failures >= 5) {
				ring_discard();
				continue;
			}
			int error = up(mapple_audio_route() == MAPPLE_AUDIO_ROUTE_RECEIVER);
			if (error == 0) {
				open = true;
				failures = 0;
				said_busy = false;
				last_sound = now;
				printf("speaker: playing on the %s\n", earpiece ? "earpiece" : "loudspeaker");
			} else if (error == EBUSY) {
				/* a call has the serial port: iOS's sound is dropped until it ends */
				if (!said_busy) {
					printf("speaker: the voice path has I2S3: iOS's sound waits\n");
					said_busy = true;
				}
				retry = now + second;
				ring_discard();
			} else {
				printf("speaker: the loudspeaker did not come up (%d)%s\n", error,
				    ++failures >= 5 ? ": five failures, it stays off" : "");
				retry = now + 5 * second;
				ring_discard();
			}
			continue;
		}
		if (!feed(false)) {
			printf("speaker: the voice path took I2S3\n");
			open = amp_on = false;
			speaker_guard_attenuation(SPEAKER_GUARD_SILENT);
			continue;
		}
		now = mach_absolute_time();     /* feed() may have moved last_sound past the loop's start */
		if (now > last_sound && now - last_sound > 3 * second) {
			down("3 s of silence, the amplifier off");
			open = false;
			continue;
		}
		bool want_earpiece = mapple_audio_route() == MAPPLE_AUDIO_ROUTE_RECEIVER;
		if (want_earpiece != earpiece) {
			int error = mt6855_speaker_amp(true, below, want_earpiece);
			earpiece = want_earpiece;
			printf("speaker: iOS moved its sound to the %s (%d)\n", earpiece ? "earpiece" : "loudspeaker", error);
			if (error != 0) {
				down("the route change failed");
				open = false;
				retry = now + 5 * second;
			}
		}
	}
}

void
mt6855_speaker_start(void)
{
	static bool started;
	thread_t t;

	if (started) {
		return;
	}
	started = true;
	(void)PE_parse_boot_argn("mp_spk", &mode, sizeof(mode));
	(void)PE_parse_boot_argn("mp_spk_below", &below, sizeof(below));
	(void)PE_parse_boot_argn("mp_spk_gain", &gain, sizeof(gain));
	(void)PE_parse_boot_argn("mp_spk_tone", &tone_secs, sizeof(tone_secs));
	below = below > 60 * 8 ? 60 * 8 : below;
	gain = gain > SPEAKER_GUARD_MAX_GAIN ? SPEAKER_GUARD_MAX_GAIN : gain;
	tone_secs = tone_secs > 30 ? 30 : tone_secs;
	if (mode == 1 && tone_secs == 0) {
		tone_secs = 3;
	}
	printf("speaker: mp_spk=%u (%u.%u dB under the factory preset, guard gain %u.%u dB, tone %u s)\n", mode, below / 8,
	    below % 8 * 10 / 8, gain / 8, gain % 8 * 10 / 8, tone_secs);
	if (mode == 0) {
		return;
	}
	if (kernel_thread_start(speaker_thread, NULL, &t) == KERN_SUCCESS) {
		thread_deallocate(t);
	}
}
#endif /* ARM64_BOARD_CONFIG_MT6781 */

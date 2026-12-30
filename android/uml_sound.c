// SPDX-License-Identifier: GPL-2.0-only
/*
 * An ordinary sound card for Linux desktops, which plays through the app. Android
 * uses /dev/uml-audio instead.
 */
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/workqueue.h>
#include <sound/core.h>
#include <sound/initval.h>
#include <sound/pcm.h>
#include "uml_mailbox.h"

/* A pipe takes this much whole or not at all, so samples stay aligned. */
#define CHUNK 4096
/* What the pipe and the phone's player hold, in frames. Lets video keep in step. */
#define HOST_DELAY 8000

static struct {
	struct delayed_work work;
	struct snd_pcm_substream *substream;
	bool running;
	snd_pcm_uframes_t position, elapsed;
	ktime_t accepted; /* when the host last took samples */
	ktime_t since; /* The pace is measured from here, */
	u64 played; /* where this many frames had been played. */
	u8 chunk[CHUNK];
} player;

static const struct snd_pcm_hardware hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID |
		SNDRV_PCM_INFO_BATCH,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_44100,
	.rate_min = 44100,
	.rate_max = 44100,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = 65536,
	.period_bytes_min = 4096, /* The timer below ticks every 10 ms. */
	.period_bytes_max = 32768,
	.periods_min = 2,
	.periods_max = 64,
};

/* Frames that may be played now without passing the end of the buffer. */
static snd_pcm_uframes_t available(struct snd_pcm_runtime *runtime)
{
	snd_pcm_uframes_t size = runtime->buffer_size, room = size - player.position;
	snd_pcm_sframes_t filled = size;

	/* Some programs let the card run on when they are late, others want it to stop. */
	if (runtime->stop_threshold < runtime->boundary)
		/* ALSA's own position may be behind ours, by less than the buffer. */
		filled = snd_pcm_playback_hw_avail(runtime) -
			 (player.position + size - runtime->status->hw_ptr % size) % size;
	/* Less than a buffer at a time, or ALSA would see no progress. */
	room = min3(room, runtime->period_size, (snd_pcm_uframes_t)CHUNK / 4);
	return clamp_t(snd_pcm_sframes_t, filled, 0, room);
}

static void restart_pace(void)
{
	player.since = ktime_get();
	player.played = 0;
}

static u64 frames_due(void)
{
	return div_u64(ktime_us_delta(ktime_get(), player.since) * 44200, USEC_PER_SEC);
}

/*
 * An empty pipe would take a short buffer whole, before the program can refill it.
 * Stay at most half a buffer ahead of the clock. The rate is slightly high, so that
 * in the end the host sets the pace.
 */
static bool too_early(struct snd_pcm_runtime *runtime, snd_pcm_uframes_t frames)
{
	return player.played + frames > frames_due() + max(runtime->buffer_size / 2,
							   runtime->period_size);
}

static void play(struct work_struct *work)
{
	struct snd_pcm_substream *substream = player.substream;
	struct snd_pcm_runtime *runtime = substream->runtime;
	int budget = 16;

	while (budget--) {
		snd_pcm_uframes_t frames, period = runtime->period_size;
		bool crossed, early;
		int n;

		scoped_guard(pcm_stream_lock_irq, substream) {
			if (!player.running)
				return;
			frames = available(runtime);
			early = frames && too_early(runtime, frames);
			memcpy(player.chunk, runtime->dma_area + player.position * 4, frames * 4);
		}
		if (early)
			break;
		if (!frames) {
			/*
			 * Everything was taken. Once that has also been heard, ALSA ends the
			 * sound or reports a gap. Until then the program may add more.
			 */
			if (frames_due() >= player.played)
				snd_pcm_period_elapsed(substream);
			break;
		}
		n = uml_sound_write(player.chunk, frames * 4);
		if (n > 0)
			player.accepted = ktime_get();
		else if (ktime_ms_delta(ktime_get(), player.accepted) > 500)
			/* Keep time by itself if the host has stopped playing. */
			player.accepted = ktime_add_ns(player.accepted,
						       div_u64(frames * NSEC_PER_SEC, 44100));
		else {
			/* Waiting for the end has a short time limit, which this restarts. */
			if (runtime->state == SNDRV_PCM_STATE_DRAINING)
				wake_up(&runtime->sleep);
			restart_pace();
			break;
		}

		scoped_guard(pcm_stream_lock_irq, substream) {
			if (!player.running)
				return;
			player.position = (player.position + frames) % runtime->buffer_size;
			player.elapsed += frames;
			player.played += frames;
			crossed = player.elapsed >= period;
			if (crossed)
				player.elapsed %= period;
		}
		if (crossed)
			snd_pcm_period_elapsed(substream);
	}
	queue_delayed_work(system_highpri_wq, &player.work, msecs_to_jiffies(10));
}

static int sound_open(struct snd_pcm_substream *substream)
{
	struct snd_pcm_runtime *runtime = substream->runtime;
	int err;

	runtime->hw = hardware;
	player.substream = substream;
	/* The phone can stall for longer than ALSA's 100 ms before it calls that an error. */
	substream->wait_time = 2000;
	err = snd_pcm_hw_constraint_minmax(runtime, SNDRV_PCM_HW_PARAM_BUFFER_SIZE, 8192, 16384);
	if (err < 0)
		return err;
	return snd_pcm_hw_constraint_integer(runtime, SNDRV_PCM_HW_PARAM_PERIODS);
}

static int sound_close(struct snd_pcm_substream *substream)
{
	return 0;
}

static int sound_prepare(struct snd_pcm_substream *substream)
{
	player.position = player.elapsed = 0;
	substream->runtime->delay = HOST_DELAY;
	return 0;
}

static int sound_trigger(struct snd_pcm_substream *substream, int command)
{
	switch (command) {
	case SNDRV_PCM_TRIGGER_START:
		player.running = true;
		player.accepted = ktime_get();
		restart_pace();
		queue_delayed_work(system_highpri_wq, &player.work, 0);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
		player.running = false;
		return 0;
	}
	return -EINVAL;
}

static int sound_sync_stop(struct snd_pcm_substream *substream)
{
	cancel_delayed_work_sync(&player.work);
	return 0;
}

static snd_pcm_uframes_t sound_pointer(struct snd_pcm_substream *substream)
{
	return player.position;
}

static const struct snd_pcm_ops sound_ops = {
	.open = sound_open,
	.close = sound_close,
	.prepare = sound_prepare,
	.trigger = sound_trigger,
	.sync_stop = sound_sync_stop,
	.pointer = sound_pointer,
};

int __init uml_sound_init(struct device *parent)
{
	struct snd_card *card;
	struct snd_pcm *pcm;
	int err = snd_card_new(parent, SNDRV_DEFAULT_IDX1, "UML", THIS_MODULE, 0, &card);

	if (err)
		return err;
	INIT_DELAYED_WORK(&player.work, play);
	strscpy(card->driver, "uml-sound");
	strscpy(card->shortname, "Phone");
	strscpy(card->longname, "The phone's sound, through the UML app");
	err = snd_pcm_new(card, "Phone", 0, 1, 0, &pcm);
	if (!err) {
		strscpy(pcm->name, "Phone");
		snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &sound_ops);
		err = snd_pcm_set_managed_buffer_all(pcm, SNDRV_DMA_TYPE_VMALLOC, NULL, 0, 0);
	}
	if (!err)
		err = snd_card_register(card);
	if (err)
		snd_card_free(card);
	return err;
}

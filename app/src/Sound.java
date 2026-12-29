package dev.rajab.umlapp;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.util.Log;

import java.io.IOException;

/** Plays the guest's sound. Android in the guest writes samples into a pipe. */
final class Sound {
    private static final int RATE = 44100, FRAME = 4;
    private final ParcelFileDescriptor source;
    private ParcelFileDescriptor guestEnd;

    Sound() throws IOException {
        int[] pipe = Native.soundPipe();
        source = ParcelFileDescriptor.adoptFd(pipe[0]);
        guestEnd = ParcelFileDescriptor.adoptFd(pipe[1]);
    }

    int guestEnd() {
        return guestEnd.getFd();
    }

    /** Call once the guest has its copy of the pipe. Ends when the guest does. */
    void play() {
        close(guestEnd);
        guestEnd = null;
        Thread player = new Thread(this::run, "uml-sound");
        player.setPriority(Thread.MAX_PRIORITY);
        player.start();
    }

    private void run() {
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_AUDIO);
        AudioTrack track = null;
        try {
            // Playback starts once this is full, which also rides out short stalls.
            int size = Math.max(RATE / 10 * FRAME, AudioTrack.getMinBufferSize(RATE,
                    AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT));
            track = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
                    .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                    .setBufferSizeInBytes(size).setTransferMode(AudioTrack.MODE_STREAM).build();
            StructPollfd ready = new StructPollfd();
            ready.fd = source.getFileDescriptor();
            ready.events = (short) OsConstants.POLLIN;
            byte[] samples = new byte[4096];
            boolean playing = false;
            while (true) {
                // Let the phone's sound hardware sleep while the guest is silent.
                if (Os.poll(new StructPollfd[]{ready}, playing ? 1000 : -1) == 0) {
                    track.pause();
                    track.flush();
                    playing = false;
                    continue;
                }
                int count = Os.read(source.getFileDescriptor(), samples, 0, samples.length);
                if (count <= 0) break;
                if (!playing) track.play();
                playing = true;
                if (track.write(samples, 0, count) < 0) throw new IOException("AudioTrack failed");
            }
        } catch (ErrnoException | IOException | RuntimeException e) {
            // The guest keeps time by itself if nobody reads its samples.
            Log.e("UmlGuest", "Sound stopped", e);
        } finally {
            if (track != null) track.release();
            close(source);
        }
    }

    /** Only needed if the guest never started. Otherwise run() cleans up. */
    void stop() {
        if (guestEnd == null) return;
        close(guestEnd);
        close(source);
        guestEnd = null;
    }

    private static void close(ParcelFileDescriptor fd) {
        try {
            fd.close();
        } catch (IOException ignored) {}
    }
}

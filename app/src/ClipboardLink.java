package dev.rajab.umlapp;

import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;
import android.util.Base64;

import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** One request at a time over the guest's private serial port. No clipboard polling. */
final class ClipboardLink {
    // Keep a complete base64 line below UML's 4096-byte serial buffer.
    private static final int LIMIT = 2048;
    private final ParcelFileDescriptor[] pair = ParcelFileDescriptor.createSocketPair();
    private int serial;

    ClipboardLink() throws IOException {}

    int guestEnd() {
        return pair[1].getFd();
    }

    void started() throws IOException {
        pair[1].close();
    }

    void close() {
        for (ParcelFileDescriptor fd : pair) {
            try {
                fd.close();
            } catch (IOException ignored) {}
        }
    }

    synchronized String exchange(String text) throws IOException {
        String id = Integer.toString(++serial);
        String request = id + " get";
        if (text != null) {
            byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
            if (bytes.length > LIMIT) throw new IOException("Copy at most 2 KiB of text.");
            request = id + " put " + Base64.encodeToString(bytes, Base64.NO_WRAP);
        }
        try (ParcelFileDescriptor socket = pair[0].dup()) {
            StructPollfd poll = new StructPollfd();
            poll.fd = socket.getFileDescriptor();
            long limit = SystemClock.elapsedRealtime() + 5000;
            byte[] data = (request + "\n").getBytes(StandardCharsets.US_ASCII);
            int offset = 0;
            StringBuilder line = new StringBuilder();
            byte[] chunk = new byte[4096];
            while (true) {
                int left = (int)(limit - SystemClock.elapsedRealtime());
                poll.events = (short)(offset < data.length ? OsConstants.POLLOUT : OsConstants.POLLIN);
                if (left <= 0 || Os.poll(new StructPollfd[]{poll}, left) <= 0)
                    throw new IOException("Alpine clipboard did not respond.");
                if (offset < data.length) {
                    offset += Os.write(poll.fd, data, offset, Math.min(1024, data.length - offset));
                    continue;
                }
                int n = Os.read(poll.fd, chunk, 0, chunk.length);
                if (n == 0) throw new IOException("Alpine clipboard disconnected.");
                for (int i = 0; i < n; i++) {
                    if (chunk[i] != '\n') {
                        if (line.length() >= 4096) throw new IOException("Clipboard response too large.");
                        line.append((char)chunk[i]);
                        continue;
                    }
                    String reply = line.toString();
                    line.setLength(0);
                    if (!reply.startsWith(id + " ")) continue;
                    String result = reply.substring(id.length() + 1);
                    if (text != null && result.equals("ok")) return null;
                    if (result.equals("large")) throw new IOException("Copy at most 2 KiB of text.");
                    if (text == null && result.startsWith("text ")) {
                        byte[] bytes = Base64.decode(result.substring(5), Base64.NO_WRAP);
                        if (bytes.length <= LIMIT) return new String(bytes, StandardCharsets.UTF_8);
                    }
                    throw new IOException("Alpine has no text or wl-clipboard is unavailable.");
                }
            }
        } catch (ErrnoException | IllegalArgumentException | IllegalStateException e) {
            throw new IOException("Alpine clipboard unavailable.", e);
        }
    }
}

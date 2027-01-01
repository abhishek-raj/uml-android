package dev.rajab.umlapp;

import android.os.SystemClock;
import android.util.Base64;

import java.io.Closeable;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.LinkedHashSet;
import java.util.Set;

/** Single-viewer, loopback-only AVC stream for a local player or an SSH tunnel. */
final class VideoStream implements AutoCloseable {
    private final ServerSocket server;
    private final String path;
    private final byte[] page;
    private final Settings.Resolution size;
    private volatile Socket client;
    private final Set<Socket> pending = new LinkedHashSet<>(); // no complete request yet
    private long newest;
    private volatile boolean closed;

    VideoStream(Settings.Resolution size, byte[] page) throws IOException {
        this.size = size;
        this.page = page;
        byte[] token = new byte[24];
        new SecureRandom().nextBytes(token);
        path = "/" + Base64.encodeToString(token, Base64.NO_WRAP | Base64.URL_SAFE);
        server = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
    }

    String url() {
        return "http://127.0.0.1:" + server.getLocalPort() + path + (interactive() ? "/" : ".h264");
    }

    boolean interactive() {
        return page != null;
    }

    private String request(Socket socket) throws IOException {
        socket.setSoTimeout(3000);
        InputStream input = socket.getInputStream();
        StringBuilder headers = new StringBuilder();
        long deadline = SystemClock.elapsedRealtime() + 3000;
        while (headers.length() < 8192 && SystemClock.elapsedRealtime() < deadline) {
            int ch = input.read();
            if (ch < 0) return "";
            headers.append((char)ch);
            int n = headers.length();
            if (ch == '\n' && n >= 4 && headers.substring(n - 4).equals("\r\n\r\n")) {
                String line = headers.substring(0, headers.indexOf("\r\n"));
                String[] parts = line.split(" ");
                if (parts.length != 3 || !parts[2].matches("HTTP/1\\.[01]")) return "";
                if (!interactive()) return parts[0].equals("GET") && parts[1].equals(path + ".h264")
                        ? "video" : "";
                if (!parts[1].startsWith(path + "/")) return "";
                String route = parts[1].substring(path.length() + 1);
                if (parts[0].equals("GET")) {
                    if (route.isEmpty()) return "page";
                    if (route.equals("video")) return "video";
                }
                if (parts[0].equals("POST") && route.startsWith("input/") &&
                        headers.toString().toLowerCase(java.util.Locale.ROOT).contains("\r\nx-uml: 1\r\n"))
                    return route;
                return "";
            }
        }
        return "";
    }

    private static void reply(OutputStream out, String type) throws IOException {
        out.write(("HTTP/1.0 200 OK\r\nContent-Type: " + type + "\r\nCache-Control: no-store\r\n" +
                "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n" +
                "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; " +
                "style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'\r\n" +
                "Connection: close\r\n\r\n").getBytes(StandardCharsets.US_ASCII));
    }

    private String event(String route) {
        String key = route.substring(6);
        if (key.equals("BACK") || key.equals("HOME") || key.equals("WAKEUP") || key.equals("cancel"))
            return key;
        if (key.matches("wheel/-?[0-9]{1,2}/-?[0-9]{1,2}")) return key.replace('/', ' ');
        if (key.matches("key/[0-9]{1,3}/[01]")) {
            int code = Integer.parseInt(key.split("/")[1]);
            if (code < 1 || code > 127 || (code >= 113 && code <= 116)) return null;
            return key.replace('/', ' ');
        }
        if (!key.matches("((down|move|up)/[0-9]{1,4}/[0-9]{1,4}|mouse/[0-9]{1,4}/[0-9]{1,4}/[0-7])"))
            return null;
        String[] fields = key.split("/");
        if (Integer.parseInt(fields[1]) >= size.width || Integer.parseInt(fields[2]) >= size.height)
            return null;
        return String.join(" ", fields);
    }

    void serve(Guest guest, long session) throws IOException {
        while (!closed) {
            Socket socket = server.accept();
            synchronized (pending) {
                if (closed) {
                    socket.close();
                    return;
                }
                // Any app can connect and send nothing. The oldest one makes room.
                if (pending.size() >= 16) {
                    Socket oldest = pending.iterator().next();
                    pending.remove(oldest);
                    oldest.close();
                }
                pending.add(socket);
            }
            new Thread(() -> handle(socket, guest, session), "uml-request").start();
        }
    }

    private void handle(Socket socket, Guest guest, long session) {
        try (Socket active = socket) {
            String route;
            try {
                route = request(active);
            } finally {
                synchronized (pending) {
                    pending.remove(active);
                }
            }
            OutputStream out = active.getOutputStream();
            if (route.equals("page")) {
                reply(out, "text/html; charset=utf-8");
                out.write(page);
            } else if (route.startsWith("input/") && client != null) {
                String command = event(route);
                if (command == null) return;
                guest.streamInput(this, command);
                reply(out, "text/plain");
            } else if (route.equals("video") && takeOver(active)) {
                sendVideo(active, guest, session);
            }
        } catch (IOException disconnected) {
            // A dropped HTTP request does not end the listener.
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } catch (RuntimeException e) {
            guest.streamFailure(this, e);
        }
    }

    /** The newest viewer wins: a reloaded page must not wait for its old connection to fail. */
    private synchronized boolean takeOver(Socket socket) throws IOException, InterruptedException {
        long request = ++newest;
        long deadline = SystemClock.elapsedRealtime() + 5000;
        if (client != null) client.close();
        while (client != null) {
            long left = deadline - SystemClock.elapsedRealtime();
            if (closed || request != newest || left <= 0) return false;
            wait(left);
        }
        if (closed || request != newest) return false;
        client = socket;
        return true;
    }

    private void sendVideo(Socket socket, Guest guest, long session) {
        try { // From here on, every way out has to clear client.
            socket.setTcpNoDelay(true);
            DataOutputStream out = new DataOutputStream(socket.getOutputStream());
            reply(out, interactive() ? "application/octet-stream" : "video/h264");
            guest.streamFrames(this, session, out);
        } catch (java.net.SocketException disconnected) {
            // The next viewer gets a fresh keyframe.
        } catch (IOException | RuntimeException e) {
            guest.streamFailure(this, e);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        } finally {
            if (interactive()) guest.streamInput(this, "cancel");
            synchronized (this) {
                client = null;
                notifyAll();
            }
        }
    }

    @Override public void close() {
        Socket viewer;
        synchronized (this) {
            closed = true;
            viewer = client;
            notifyAll();
        }
        closeQuietly(server);
        synchronized (pending) {
            for (Socket request : pending) closeQuietly(request);
        }
        if (viewer != null) closeQuietly(viewer);
    }

    private static void closeQuietly(Closeable closeable) {
        try {
            closeable.close();
        } catch (IOException ignored) {}
    }
}

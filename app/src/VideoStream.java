package dev.rajab.umlapp;

import android.os.SystemClock;
import android.util.Base64;

import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;

/** Single-viewer, loopback-only AVC stream for a local player or an SSH tunnel. */
final class VideoStream implements AutoCloseable {
    private final ServerSocket server;
    private final String path;
    private final byte[] page;
    private final Settings.Resolution size;
    private volatile Socket client;
    private volatile Socket pending;
    private volatile boolean closed;

    VideoStream(Settings.Resolution size, byte[] page) throws IOException {
        this.size = size;
        this.page = page;
        byte[] token = new byte[24];
        new SecureRandom().nextBytes(token);
        path = "/" + Base64.encodeToString(token, Base64.NO_WRAP | Base64.URL_SAFE);
        server = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"));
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
            pending = socket;
            boolean handedOff = false;
            try {
                if (closed) return;
                String route = request(socket);
                OutputStream out = socket.getOutputStream();
                if (route.equals("page")) {
                    reply(out, "text/html; charset=utf-8");
                    out.write(page);
                } else if (route.startsWith("input/") && client != null) {
                    String command = event(route);
                    if (command == null) continue;
                    guest.streamInput(this, command);
                    reply(out, "text/plain");
                } else if (route.equals("video") && client == null) {
                    socket.setTcpNoDelay(true);
                    client = socket;
                    if (closed) return;
                    new Thread(() -> sendVideo(socket, guest, session), "uml-encoder").start();
                    handedOff = true;
                }
            } catch (java.net.SocketException | java.net.SocketTimeoutException disconnected) {
                // A dropped HTTP request does not end the listener.
            } finally {
                if (!handedOff) socket.close();
                pending = null;
            }
        }
    }

    private void sendVideo(Socket socket, Guest guest, long session) {
        try (Socket active = socket) {
            DataOutputStream out = new DataOutputStream(active.getOutputStream());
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
            client = null;
        }
    }

    @Override public void close() {
        closed = true;
        try {
            server.close();
        } catch (IOException ignored) {}
        Socket request = pending;
        if (request != null) try {
            request.close();
        } catch (IOException ignored) {}
        Socket socket = client;
        if (socket != null) try {
            socket.close();
        } catch (IOException ignored) {}
    }
}

package dev.rajab.umlapp;

import android.os.SystemClock;
import android.util.Base64;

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
    private volatile Socket client;
    private volatile boolean closed;

    VideoStream() throws IOException {
        byte[] token = new byte[24];
        new SecureRandom().nextBytes(token);
        path = "/" + Base64.encodeToString(token, Base64.NO_WRAP | Base64.URL_SAFE) + ".h264";
        server = new ServerSocket(0, 1, InetAddress.getByName("127.0.0.1"));
    }

    String url() {
        return "http://127.0.0.1:" + server.getLocalPort() + path;
    }

    private boolean request(Socket socket) throws IOException {
        socket.setSoTimeout(3000);
        InputStream input = socket.getInputStream();
        StringBuilder headers = new StringBuilder();
        long deadline = SystemClock.elapsedRealtime() + 3000;
        while (headers.length() < 8192 && SystemClock.elapsedRealtime() < deadline) {
            int ch = input.read();
            if (ch < 0) return false;
            headers.append((char)ch);
            int n = headers.length();
            if (ch == '\n' && n >= 4 && headers.substring(n - 4).equals("\r\n\r\n")) {
                String line = headers.substring(0, headers.indexOf("\r\n"));
                return line.equals("GET " + path + " HTTP/1.1") || line.equals("GET " + path + " HTTP/1.0");
            }
        }
        return false;
    }

    void serve(Guest guest, long session) throws IOException, InterruptedException {
        while (!closed) {
            try (Socket socket = server.accept()) {
                client = socket;
                if (closed) return;
                try {
                    if (!request(socket)) continue;
                    socket.setTcpNoDelay(true);
                    OutputStream out = socket.getOutputStream();
                    out.write(("HTTP/1.0 200 OK\r\nContent-Type: video/h264\r\n" +
                            "Cache-Control: no-store\r\nConnection: close\r\n\r\n")
                            .getBytes(StandardCharsets.US_ASCII));
                    guest.streamFrames(this, session, out);
                } catch (java.net.SocketException | java.net.SocketTimeoutException disconnected) {
                    // The next connection gets a new codec and its own keyframe.
                } finally {
                    client = null;
                }
            }
        }
    }

    @Override public void close() {
        closed = true;
        try {
            server.close();
        } catch (IOException ignored) {}
        Socket socket = client;
        if (socket != null) try {
            socket.close();
        } catch (IOException ignored) {}
    }
}

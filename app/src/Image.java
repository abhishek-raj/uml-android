package dev.rajab.umlapp;

import android.content.Context;
import android.os.StatFs;

import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;
import java.util.Arrays;
import java.util.Collections;

/** Android's system disk, built on the phone from ReDroid's published image. */
final class Image {
    interface Progress {
        void update(String step, int percent);
    }

    // redroid/redroid:12.0.0_64only-latest, its only ARM64 layer. See android/fetch.py.
    private static final String DIGEST =
            "d84d394d90eb819cc146e8642a7b0d7fb3840fa4f7757c2d101a27fca1473780";
    static final int DOWNLOAD_MB = 580;
    private static final long NEEDED = 2800L << 20;
    private static final String[] OVERLAY = {"uml-init", "uml-display.sh", "uml-boot-probe.rc",
            "uml-bluetooth.xml", "uml-display.jar", "uml-hwcomposer.so"};

    final File dir, root, data;
    private final Context context;
    private final File host, version;
    private volatile Uml installer;
    private volatile boolean cancelled;

    Image(Context context) {
        this.context = context;
        dir = new File(context.getFilesDir(), "android");
        root = new File(dir, "root.img");
        data = new File(dir, "data.img");
        host = new File(dir, "host");
        version = new File(dir, "version");
    }

    boolean installed() {
        return root.exists();
    }

    /** Downloads and installs Android, or only refreshes this app's own files in it. */
    void prepare(Progress progress) throws IOException {
        host.mkdirs();
        if (!installed()) {
            File layer = new File(host, "layer.tar.gz"), part = new File(dir, "root.img.part");
            Files.deleteIfExists(part.toPath());
            long needed = NEEDED - layer.length() - new File(host, "layer.part").length();
            if (new StatFs(dir.getPath()).getAvailableBytes() < needed)
                throw new IOException("Setup needs about " + (needed >> 20) + " MB of free storage.");
            if (!layer.exists()) fetch(layer, progress);
            blank(part);
            setup(part, progress);
            if (!part.renameTo(root)) throw new IOException("Cannot save the system disk");
            Files.deleteIfExists(layer.toPath());
        } else if (!current().equals(installedVersion())) {
            // Setup skips the archive when it is absent.
            Files.deleteIfExists(new File(host, "layer.tar.gz").toPath());
            Files.deleteIfExists(version.toPath());
            setup(root, progress);
        }
        if (!data.exists()) reset();
        Files.write(version.toPath(), current().getBytes(StandardCharsets.UTF_8));
    }

    /** Call before prepare(), under the lock that guards cancel(). */
    void begin() {
        cancelled = false;
    }

    /** Stops a first install. A refresh of an existing disk is short and must finish. */
    void cancel() {
        cancelled = true;
        Uml running = installer;
        if (running != null && !installed()) running.kill();
    }

    /** Replaces /data with an empty disk. */
    void reset() throws IOException {
        File part = new File(dir, "data.img.part");
        blank(part);
        if (!part.renameTo(data)) throw new IOException("Cannot save the data disk");
    }

    void remove() throws IOException {
        for (File file : new File[]{root, data, version, new File(host, "layer.tar.gz"),
                new File(host, "layer.part")})
            Files.deleteIfExists(file.toPath());
    }

    private String current() throws IOException {
        try (InputStream in = context.getAssets().open("guest/version")) {
            return new String(all(in), StandardCharsets.UTF_8).trim();
        }
    }

    private String installedVersion() throws IOException {
        return version.exists()
                ? new String(Files.readAllBytes(version.toPath()), StandardCharsets.UTF_8).trim() : "";
    }

    private static byte[] all(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buffer = new byte[8192];
        for (int n; (n = in.read(buffer)) > 0;) out.write(buffer, 0, n);
        return out.toByteArray();
    }

    /** Expands the empty ext4 disk made by app/sparse.py. */
    private void blank(File to) throws IOException {
        Files.deleteIfExists(to.toPath());
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(
                context.getAssets().open("empty.bin")));
             RandomAccessFile out = new RandomAccessFile(to, "rw")) {
            out.setLength(in.readLong());
            byte[] block = new byte[4096];
            while (true) {
                long index;
                try {
                    index = in.readInt() & 0xffffffffL;
                } catch (EOFException end) {
                    break;
                }
                in.readFully(block);
                out.seek(index * 4096);
                out.write(block);
            }
            out.getFD().sync();
        }
    }

    private void setup(File disk, Progress progress) throws IOException {
        for (String name : OVERLAY) Uml.asset(context, "guest/" + name, new File(host, name));
        File initrd = new File(dir, "setup.cpio");
        Uml.asset(context, "setup.cpio", initrd);
        progress.update("Installing Android", 0);
        String[] result = {""};
        Uml uml = new Uml(context, dir, Arrays.asList("mem=512M", "ncpus=2", "initrd=" + initrd,
                "rdinit=/init", "ubd0=" + disk, "hostfs=" + host), Collections.emptyList());
        installer = uml;
        if (cancelled) cancel();
        uml.read(line -> {
            if (!line.startsWith("setup: ")) return;
            result[0] = line.substring(7);
            if (result[0].endsWith("%")) progress.update("Installing Android",
                    Integer.parseInt(result[0].substring(0, result[0].length() - 1)));
        });
        installer = null;
        if (cancelled && disk != root) throw new IOException("Setup was stopped.");
        if (!result[0].equals("done"))
            throw new IOException("Setup " + (result[0].isEmpty() ? "failed to start" : result[0]));
    }

    /** Uses a copy placed in the app's external folder, or downloads one. */
    private void fetch(File layer, Progress progress) throws IOException {
        File part = new File(host, "layer.part");
        File supplied = new File(context.getExternalFilesDir(null), "layer.tar.gz");
        if (supplied.exists()) {
            progress.update("Importing Android", 0);
            Files.copy(supplied.toPath(), part.toPath(), StandardCopyOption.REPLACE_EXISTING);
        } else {
            download(part, progress);
        }
        progress.update("Checking the image", 0);
        if (!sha256(part).equals(DIGEST)) {
            Files.deleteIfExists(part.toPath());
            throw new IOException("The Android image is damaged. Try again.");
        }
        if (!part.renameTo(layer)) throw new IOException("Cannot save the Android image");
    }

    private static HttpURLConnection open(String url) throws IOException {
        HttpURLConnection connection = (HttpURLConnection) new URL(url).openConnection();
        connection.setConnectTimeout(30000);
        connection.setReadTimeout(60000);
        return connection;
    }

    private void download(File part, Progress progress) throws IOException {
        progress.update("Downloading Android", 0);
        String token;
        HttpURLConnection auth = open("https://auth.docker.io/token?service=registry.docker.io"
                + "&scope=repository:redroid/redroid:pull");
        try (InputStream in = auth.getInputStream()) {
            token = new JSONObject(new String(all(in), StandardCharsets.UTF_8)).getString("token");
        } catch (org.json.JSONException e) {
            throw new IOException("Unexpected reply from Docker Hub", e);
        } finally {
            auth.disconnect();
        }
        HttpURLConnection blob = open("https://registry-1.docker.io/v2/redroid/redroid/blobs/sha256:"
                + DIGEST);
        // The registry redirects to storage that must not receive the token.
        blob.setInstanceFollowRedirects(false);
        blob.setRequestProperty("Authorization", "Bearer " + token);
        int status = blob.getResponseCode();
        String location = blob.getHeaderField("Location");
        if (status >= 300 && status < 400 && location != null && location.startsWith("https://")) {
            blob.disconnect();
            blob = open(location);
        }
        long have = part.length();
        if (have > 0) blob.setRequestProperty("Range", "bytes=" + have + "-");
        try {
            status = blob.getResponseCode();
            boolean resumed = status == HttpURLConnection.HTTP_PARTIAL;
            if (!resumed) have = 0;
            // 416: the file was already complete.
            if (status != 416) {
                if (status != HttpURLConnection.HTTP_OK && !resumed)
                    throw new IOException("Download failed: HTTP " + status);
                long total = have + blob.getContentLengthLong();
                try (InputStream in = blob.getInputStream();
                     OutputStream out = new FileOutputStream(part, resumed)) {
                    byte[] buffer = new byte[1 << 18];
                    int last = -1;
                    for (int n; (n = in.read(buffer)) > 0;) {
                        if (cancelled) throw new IOException("Setup was stopped. It continues where it left off.");
                        out.write(buffer, 0, n);
                        have += n;
                        int percent = total > 0 ? (int) (have * 100 / total) : 0;
                        if (percent != last) progress.update("Downloading Android", last = percent);
                    }
                }
            }
        } finally {
            blob.disconnect();
        }
    }

    private static String sha256(File file) throws IOException {
        try (InputStream in = new FileInputStream(file)) {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            byte[] buffer = new byte[1 << 20];
            for (int n; (n = in.read(buffer)) > 0;) digest.update(buffer, 0, n);
            StringBuilder out = new StringBuilder();
            for (byte b : digest.digest()) out.append(String.format("%02x", b));
            return out.toString();
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }
}

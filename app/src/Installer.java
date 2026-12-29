package dev.rajab.umlapp;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.os.StatFs;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Enumeration;
import java.util.function.BooleanSupplier;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipFile;

/** Hands an app chosen on the phone to android/install.sh in the guest. */
final class Installer {
    private static final String[][] REASONS = {
            {"NO_MATCHING_ABIS", "it has no 64-bit ARM version."},
            {"OLDER_SDK", "it needs a newer Android version."},
            {"DEPRECATED_SDK_VERSION", "it was made for a much older Android version."},
            {"UPDATE_INCOMPATIBLE", "the installed copy has a different signature. Uninstall that first."},
            {"VERSION_DOWNGRADE", "a newer version is already installed."},
            {"INSUFFICIENT_STORAGE", "Android has too little free storage."},
            {"not enough space", "Android has too little free storage."},
            {"MISSING_SPLIT", "this file is only a part of the app. Choose its .apks, .apkm or .xapk file."},
            {"NO_CERTIFICATES", "it is not signed."},
            {"NOT_APK", "the file is damaged."}};

    private static final long RESERVE = 200L << 20;

    private Installer() {}

    static String name(ContentResolver resolver, Uri uri) {
        try (Cursor cursor = resolver.query(uri, new String[]{OpenableColumns.DISPLAY_NAME},
                null, null, null)) {
            if (cursor != null && cursor.moveToFirst() && cursor.getString(0) != null)
                return cursor.getString(0);
        } catch (RuntimeException ignored) {}
        return "the app";
    }

    /** Returns null when the app was installed, or why it was not. */
    static String install(ContentResolver resolver, Uri uri, File share, BooleanSupplier running)
            throws IOException {
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) throw new IOException("Cannot read the file");
            return install(in, share, running);
        } catch (SecurityException e) {
            throw new IOException("Cannot read the file", e);
        }
    }

    static String install(InputStream in, File share, BooleanSupplier running) throws IOException {
        File part = new File(share, "install." + System.nanoTime()), ready = new File(share, "install");
        File result = new File(share, "result");
        check(running); // Opening the file can outlast the guest.
        Files.deleteIfExists(result.toPath());
        if (!part.mkdir()) throw new IOException("Cannot save the app");
        try {
            File file = new File(part, "base.apk");
            copy(in, file, running);
            unpack(file, part, running);
            // The guest's disk grows by about as much again, plus unpacked libraries. It
            // fails badly if the phone's storage fills up.
            long size = 0;
            for (File apk : part.listFiles()) size += apk.length();
            space(part, size * 3 / 2 + RESERVE);
            check(running);
            if (!part.renameTo(ready)) throw new IOException("Cannot save the app");
        } finally {
            delete(part);
        }
        while (!result.exists()) {
            check(running);
            try {
                Thread.sleep(250);
            } catch (InterruptedException e) {
                throw new IOException(e);
            }
        }
        String text = new String(Files.readAllBytes(result.toPath()), StandardCharsets.UTF_8).trim();
        Files.deleteIfExists(result.toPath());
        if (text.startsWith("Success")) return null;
        for (String[] reason : REASONS) if (text.contains(reason[0])) return reason[1];
        return text.isEmpty() ? "Android gave no reason." : text;
    }

    /** Replaces a bundle of split APKs with the APKs in it. */
    private static void unpack(File file, File dir, BooleanSupplier running) throws IOException {
        File bundle = new File(dir, "bundle");
        try (ZipFile zip = new ZipFile(file)) {
            if (zip.getEntry("AndroidManifest.xml") != null) return;
            if (zip.getEntry("toc.pb") != null)
                throw new IOException("Bundles made by bundletool are not supported.");
            if (!file.renameTo(bundle)) throw new IOException("Cannot save the app");
            int count = 0;
            for (Enumeration<? extends ZipEntry> entries = zip.entries(); entries.hasMoreElements();) {
                ZipEntry entry = entries.nextElement();
                // Folders can hold alternatives that must not be installed together.
                if (entry.getName().contains("/") || !entry.getName().endsWith(".apk")) continue;
                try (InputStream in = zip.getInputStream(entry)) {
                    copy(in, new File(dir, "split" + count++ + ".apk"), running);
                }
            }
            if (count == 0) throw new IOException("This file is not an Android app.");
        } catch (ZipException e) {
            throw new IOException("This file is not an Android app, or it is damaged.", e);
        }
        Files.delete(bundle.toPath());
    }

    private static void copy(InputStream in, File to, BooleanSupplier running) throws IOException {
        try (OutputStream out = new FileOutputStream(to)) {
            byte[] buffer = new byte[1 << 18];
            for (int n; (n = in.read(buffer)) > 0;) {
                check(running);
                space(to.getParentFile(), RESERVE);
                out.write(buffer, 0, n);
            }
        }
    }

    private static void space(File dir, long needed) throws IOException {
        long missing = needed - new StatFs(dir.getPath()).getAvailableBytes();
        if (missing > 0) throw new IOException("Free at least " + ((missing >> 20) + 1)
                + " MiB more storage on your phone.");
    }

    private static void check(BooleanSupplier running) throws IOException {
        if (!running.getAsBoolean()) throw new IOException("Android stopped before it finished.");
    }

    static void delete(File file) {
        File[] files = file.listFiles();
        if (files != null) for (File child : files) delete(child);
        file.delete();
    }
}

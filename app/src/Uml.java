package dev.rajab.umlapp;

import android.content.Context;
import android.os.ParcelFileDescriptor;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.function.Consumer;

/** One UML guest process and its console output. */
final class Uml {
    final int pid;
    private final ParcelFileDescriptor output;

    /** Kernel arguments go before the init arguments, as UML expects. */
    Uml(Context context, File dir, List<String> kernel, List<String> init, int... keep)
            throws IOException {
        String libs = context.getApplicationInfo().nativeLibraryDir;
        // A PID file left by a killed guest can make UML pick another name for its
        // management socket. Each directory is only used by one guest at a time.
        File run = new File(dir, "run");
        delete(run);
        run.mkdirs();
        List<String> argv = new ArrayList<>();
        Collections.addAll(argv, libs + "/libvmlinux.so", "seccomp=auto", "seccomp_spin=100",
                "uml_dir=" + run, "stub_exe=" + libs + "/libuml-stub.so",
                "con=null", "con0=null,fd:1", "ssl=null", "panic=1");
        argv.addAll(kernel);
        argv.add("--");
        argv.addAll(init);
        String[] env = {"PATH=/system/bin", "HOME=" + dir, "TMPDIR=" + context.getCacheDir(),
                "UML_RAM_MEMFD=1"};
        ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        output = pipe[0];
        try {
            pid = Native.spawn(argv.toArray(new String[0]), env, dir.getPath(),
                    pipe[1].getFd(), keep);
        } catch (IOException e) {
            output.close();
            throw e;
        } finally {
            pipe[1].close();
        }
        long cores = Cores.fast();
        if (cores != 0) Cores.keep(pid, cores);
    }

    /** Passes on console lines until the guest exits, then returns its status. */
    int read(Consumer<String> line) throws IOException {
        try (BufferedReader in = new BufferedReader(new InputStreamReader(
                new FileInputStream(output.getFileDescriptor()), StandardCharsets.UTF_8))) {
            for (String text; (text = in.readLine()) != null;) line.accept(text);
        } finally {
            output.close();
        }
        return Native.waitFor(pid);
    }

    private static void delete(File file) {
        File[] files = file.listFiles();
        if (files != null) for (File inner : files) delete(inner);
        file.delete();
    }

    void kill() {
        try {
            Os.kill(-pid, OsConstants.SIGKILL);
        } catch (ErrnoException ignored) {}
    }

    static void asset(Context context, String name, File to) throws IOException {
        try (InputStream in = context.getAssets().open(name)) {
            Files.copy(in, to.toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
    }
}

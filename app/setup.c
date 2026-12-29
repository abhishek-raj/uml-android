/*
 * PID 1 of a short-lived guest that installs a container layer or root archive.
 * /dev/ubda is an empty ext4 image and /host is a directory of the app holding
 * layer.tar.gz (first install only) and the files listed in android[] or alpine[].
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <zlib.h>

static const struct file { const char *from, *to; mode_t mode; } android[] = {
    {"/host/uml-init", "/root/uml-init", 0755},
    {"/host/uml-display.sh", "/root/system/bin/uml-display.sh", 0644},
    {"/host/uml-install.sh", "/root/system/bin/uml-install.sh", 0644},
    {"/host/uml-boot-probe.rc", "/root/system/etc/init/uml-boot-probe.rc", 0644},
    {"/host/uml-bluetooth.xml", "/root/system/etc/permissions/uml-bluetooth.xml", 0644},
    {"/host/uml-display.jar", "/root/system/framework/uml-display.jar", 0644},
    {"/host/uml-hwcomposer.so", "/root/vendor/lib64/hw/hwcomposer.uml.so", 0644},
    {"/host/uml-audio.so", "/root/vendor/lib64/hw/audio.primary.uml.so", 0644},
    {0},
}, alpine[] = {
    {"/host/uml-alpine.sh", "/root/uml-init", 0755},
    {0},
};

static void finish(const char *format, ...) __attribute__((noreturn, format(printf, 1, 2)));
static void finish(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("setup: ");
    vprintf(format, args);
    printf("\n");
    va_end(args);
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    _exit(1);
}

static void need(gzFile in, void *buffer, unsigned size) {
    int n = gzread(in, buffer, size);
    if (n != (int)size) finish("failed: archive ends early");
}

static void skip(gzFile in, unsigned long long size) {
    static char drop[65536];
    while (size) {
        unsigned n = size < sizeof(drop) ? size : sizeof(drop);
        need(in, drop, n);
        size -= n;
    }
}

static unsigned long long number(const char *field, size_t size) {
    unsigned long long value = 0;
    if (field[0] & 0x80) { /* GNU base-256 */
        for (size_t i = 1; i < size; ++i) value = value << 8 | (unsigned char)field[i];
        return value;
    }
    for (size_t i = 0; i < size && field[i]; ++i)
        if (field[i] >= '0' && field[i] <= '7') value = value * 8 + (field[i] - '0');
    return value;
}

static char *text(gzFile in, unsigned long long size) {
    if (size > 1 << 20) finish("failed: oversized header");
    char *s = calloc(1, size + 1);
    if (!s) finish("failed: out of memory");
    need(in, s, size);
    skip(in, -size & 511);
    return s;
}

/* Paths are used after chroot(), so they cannot leave the image. */
static const char *clean(const char *path) {
    while (*path == '/' || (path[0] == '.' && path[1] == '/')) ++path;
    return *path ? path : ".";
}

enum { MAX_XATTRS = 16 };
static struct { char *name, *value; size_t size; } xattrs[MAX_XATTRS];
static int xattr_count;

static void pax(char *data, size_t size, char **path, char **link, unsigned long long *length) {
    for (char *p = data, *end = data + size; p < end;) {
        char *key;
        size_t n = strtoul(p, &key, 10);
        if (!n || p + n > end || *key != ' ') finish("failed: bad PAX header");
        ++key;
        char *value = memchr(key, '=', p + n - key);
        if (!value) finish("failed: bad PAX record");
        *value++ = 0;
        size_t bytes = p + n - 1 - value;
        value[bytes] = 0;
        if (!strcmp(key, "path")) *path = value;
        else if (!strcmp(key, "linkpath")) *link = value;
        else if (!strcmp(key, "size")) *length = strtoull(value, NULL, 10);
        else if (!strncmp(key, "SCHILY.xattr.", 13) && xattr_count < MAX_XATTRS) {
            xattrs[xattr_count].name = key + 13;
            xattrs[xattr_count].value = value;
            xattrs[xattr_count++].size = bytes;
        }
        p += n;
    }
}

static void extract(gzFile in, unsigned long long total) {
    char header[512], name[257], target[101];
    char *long_path = NULL, *long_link = NULL, *extended = NULL;
    unsigned long long pax_size = 0;
    int percent = -1;
    unsigned long count = 0;
    static char buffer[262144];
    for (;;) {
        need(in, header, sizeof(header));
        if (!header[0]) break;
        unsigned long long size = number(header + 124, 12);
        char type = header[156];
        if (type == 'L' || type == 'K') {
            *(type == 'L' ? &long_path : &long_link) = text(in, size);
            continue;
        }
        if (type == 'x') {
            free(extended);
            extended = text(in, size);
            pax(extended, size, &long_path, &long_link, &pax_size);
            continue;
        }
        if (type == 'g') {
            skip(in, (size + 511) & ~511ULL);
            continue;
        }
        if (pax_size) size = pax_size;
        if (!memcmp(header + 257, "ustar", 5) && header[262] == 0 && header[345])
            snprintf(name, sizeof(name), "%.155s/%.100s", header + 345, header);
        else
            snprintf(name, sizeof(name), "%.100s", header);
        snprintf(target, sizeof(target), "%.100s", header + 157);
        const char *path = clean(long_path ? long_path : name);
        const char *linked = long_link ? long_link : target;
        mode_t mode = number(header + 100, 8) & 07777;
        uid_t uid = number(header + 108, 8);
        gid_t gid = number(header + 116, 8);
        dev_t dev = makedev(number(header + 329, 8), number(header + 337, 8));
        int failed = 0;
        if (type != '5') unlink(path);
        if (type == '0' || type == 0 || type == '7') {
            int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            if (fd < 0) finish("failed: create %s: %s", path, strerror(errno));
            for (unsigned long long left = size; left;) {
                unsigned n = left < sizeof(buffer) ? left : sizeof(buffer);
                need(in, buffer, n);
                if (write(fd, buffer, n) != (ssize_t)n) finish("failed: write %s: %s", path, strerror(errno));
                left -= n;
            }
            skip(in, -size & 511);
            failed = close(fd);
        } else if (type == '1') {
            failed = link(clean(linked), path);
        } else if (type == '2') {
            failed = symlink(linked, path);
        } else if (type == '5') {
            failed = mkdir(path, 0700) && errno != EEXIST;
        } else if (type == '3' || type == '4') {
            failed = mknod(path, (type == '3' ? S_IFCHR : S_IFBLK) | 0600, dev);
        } else if (type == '6') {
            failed = mkfifo(path, 0600);
        } else {
            finish("failed: unsupported entry type %d", type);
        }
        if (failed) finish("failed: %s: %s", path, strerror(errno));
        if (type != '1') {
            /* chown clears set-ID bits and capabilities, so it goes first. */
            if (lchown(path, uid, gid)) finish("failed: owner of %s", path);
            if (type != '2' && chmod(path, mode)) finish("failed: mode of %s", path);
            for (int i = 0; i < xattr_count; ++i)
                if (lsetxattr(path, xattrs[i].name, xattrs[i].value, xattrs[i].size, 0) &&
                    errno != EOPNOTSUPP)
                    finish("failed: attribute %s of %s", xattrs[i].name, path);
        }
        ++count;
        xattr_count = 0;
        pax_size = 0;
        long_path = long_link = NULL;
        int now = gzoffset(in) * 100 / total;
        if (now != percent) printf("setup: %d%%\n", percent = now);
    }
    printf("setup: %lu entries\n", count);
}

static void copy(const char *from, const char *to, mode_t mode) {
    static char buffer[65536];
    int in = open(from, O_RDONLY), n;
    unlink(to);
    int out = open(to, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (in < 0 || out < 0) finish("failed: install %s: %s", to, strerror(errno));
    while ((n = read(in, buffer, sizeof(buffer))) > 0)
        if (write(out, buffer, n) != n) finish("failed: write %s", to);
    if (n < 0 || fchown(out, 0, 0) || fchmod(out, mode) || close(out)) finish("failed: install %s", to);
    close(in);
}

/* The argument "alpine" selects its files instead of Android's. */
int main(int argc, char **argv) {
    if (getpid() != 1) return 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    umask(0);
    mkdir("/dev", 0755);
    mkdir("/host", 0755);
    mkdir("/root", 0755);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL)) finish("failed: devtmpfs: %s", strerror(errno));
    if (mount("none", "/host", "hostfs", 0, NULL)) finish("failed: hostfs: %s", strerror(errno));
    if (mount("/dev/ubda", "/root", "ext4", MS_NOATIME, NULL)) finish("failed: disk: %s", strerror(errno));
    struct stat st;
    if (!stat("/host/layer.tar.gz", &st)) {
        gzFile in = gzopen("/host/layer.tar.gz", "rb");
        if (!in) finish("failed: open archive");
        gzbuffer(in, 1 << 20);
        int top = open("/", O_RDONLY | O_DIRECTORY);
        if (top < 0 || chroot("/root") || chdir("/")) finish("failed: chroot");
        extract(in, st.st_size);
        if (fchdir(top) || chroot(".")) finish("failed: leave chroot");
        close(top);
        gzclose(in);
    }
    const struct file *file = argc > 1 && !strcmp(argv[1], "alpine") ? alpine : android;
    for (; file->from; ++file) copy(file->from, file->to, file->mode);
    /* Unmounting does not report blocks that failed to reach a full phone. */
    int disk = open("/root", O_RDONLY | O_DIRECTORY);
    if (disk < 0 || syncfs(disk) || close(disk)) finish("failed: save: %s", strerror(errno));
    if (umount("/root")) finish("failed: unmount: %s", strerror(errno));
    finish("done");
}

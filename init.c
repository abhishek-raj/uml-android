#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long long now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void benchmark(void) {
    unsigned long long x = now_ns();
    for (int round = 0; round < 5; ++round) {
        long long start = now_ns();
        for (int i = 0; i < 100000000; ++i)
            x = x * 6364136223846793005ULL + 1;
        long long cpu = now_ns() - start;
        start = now_ns();
        for (int i = 0; i < 20000; ++i)
            if (syscall(SYS_getpid) < 0) return;
        printf("bench: cpu_us=%lld getpid_ns=%lld checksum=%llu\n",
               cpu / 1000, (now_ns() - start) / 20000, x);
    }
}

static void report(const char *name, long long start, int count) {
    printf("bench: %s_ns=%lld\n", name, (now_ns() - start) / count);
}

/* Cost of each kind of guest-to-kernel trip. */
static void benchmark_traps(void) {
    enum { PAGES = 4096, SWITCHES = 4000, FORKS = 100 };
    size_t size = PAGES * 4096UL;
    for (int round = 0; round < 3; ++round) {
        long long clock = now_ns();
        for (int i = 0; i < 20000; ++i) now_ns();
        report("clock_gettime", clock, 20000);

        char *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) return;
        long long start = now_ns();
        for (size_t i = 0; i < size; i += 4096) p[i] = 1;
        report("anon_fault", start, PAGES);
        munmap(p, size);

        int fd = syscall(SYS_memfd_create, "bench", 0);
        if (fd < 0 || ftruncate(fd, size)) return;
        volatile char *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) return;
        for (size_t i = 0; i < size; i += 4096) m[i] = 1;
        munmap((void *)m, size);
        m = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
        if (m == MAP_FAILED) return;
        start = now_ns();
        for (size_t i = 0; i < size; i += 4096) (void)m[i];
        report("cached_file_read_per_page", start, PAGES);
        munmap((void *)m, size);
        close(fd);

        int ping[2], pong[2];
        char byte = 0;
        if (pipe(ping) || pipe(pong)) return;
        pid_t pid = fork();
        if (pid < 0) return;
        if (!pid) {
            for (int i = 0; i < SWITCHES; ++i)
                if (read(ping[0], &byte, 1) != 1 || write(pong[1], &byte, 1) != 1) _exit(1);
            _exit(0);
        }
        start = now_ns();
        for (int i = 0; i < SWITCHES; ++i)
            if (write(ping[1], &byte, 1) != 1 || read(pong[0], &byte, 1) != 1) return;
        report("pipe_round_trip", start, SWITCHES);
        waitpid(pid, NULL, 0);
        close(ping[0]); close(ping[1]); close(pong[0]); close(pong[1]);

        start = now_ns();
        for (int i = 0; i < FORKS; ++i) {
            pid = fork();
            if (pid < 0) return;
            if (!pid) _exit(0);
            waitpid(pid, NULL, 0);
        }
        report("fork_exit", start, FORKS);
    }
}

static int probe(const char *path) {
    struct binder_version v = {0};
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, BINDER_VERSION, &v) < 0) {
        printf("probe: %s: %s\n", path, strerror(errno));
        if (fd >= 0) close(fd);
        return 1;
    }
    close(fd);
    printf("probe: %s protocol %d\n", path, v.protocol_version);
    return v.protocol_version != BINDER_CURRENT_PROTOCOL_VERSION;
}

static int probe_disk(void) {
    if (mkdir("/mnt", 0755) || mount("/dev/ubda", "/mnt", "ext4", 0, NULL))
        return 1;
    int fd = open("/mnt/probe", O_CREAT | O_TRUNC | O_WRONLY, 0600);
    if (fd < 0 || write(fd, "uml", 3) != 3 || fsync(fd) || close(fd) ||
        umount("/mnt") || mount("/dev/ubda", "/mnt", "ext4", MS_RDONLY, NULL))
        return 1;
    char data[3];
    fd = open("/mnt/probe", O_RDONLY);
    if (fd < 0 || read(fd, data, sizeof(data)) != 3 || close(fd) || umount("/mnt"))
        return 1;
    if (memcmp(data, "uml", 3)) {
        errno = EIO;
        return 1;
    }
    return 0;
}

static int probe_display(void) {
    static unsigned char pixels[480 * 800 * 4];
    unsigned char requested;
    int fd = open("/dev/uml-display", O_RDWR | O_CLOEXEC);
    if (fd < 0) return 1;
    memset(pixels, 0xa5, sizeof(pixels));
    int failed = read(fd, &requested, 1) != 1 || requested != 1 ||
                 write(fd, pixels, 1) != -1 || errno != EINVAL ||
                 write(fd, pixels, sizeof(pixels)) != sizeof(pixels) ||
                 read(fd, &requested, 1) != 1 || requested != 0 ||
                 write(fd, pixels, sizeof(pixels)) != -1 || errno != EAGAIN;
    close(fd);
    return failed;
}

/* Like ART: write through one mapping, flush and run through a read/execute one. */
static void jit_child(int write_to_code) {
    static const uint32_t code[] = {0x52800540, 0xd65f03c0}; /* mov w0, #42; ret */
    int fd = syscall(SYS_memfd_create, "jit", 0);
    if (fd < 0 || ftruncate(fd, 4096)) _exit(1);
    char *rw = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    char *rx = mmap(NULL, 4096, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    if (rw == MAP_FAILED || rx == MAP_FAILED) _exit(2);
    memcpy(rw, code, sizeof(code));
    if (write_to_code) *(volatile char *)rx = 0;
    __builtin___clear_cache(rx, rx + sizeof(code));
    _exit(((int (*)(void))rx)() == 42 ? 0 : 3);
}

static int probe_jit(void) {
    int status[2];
    for (int i = 0; i < 2; ++i) {
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (!pid) jit_child(i);
        if (waitpid(pid, &status[i], 0) != pid) return 1;
    }
    printf("probe: JIT flush status=%#x, code write status=%#x\n", status[0], status[1]);
    return status[0] != 0 || !WIFSIGNALED(status[1]) || WTERMSIG(status[1]) != SIGSEGV;
}

static long long clock_ns(int clock, int raw) {
    struct timespec t = {0};
    if (raw ? syscall(SYS_clock_gettime, clock, &t) : clock_gettime(clock, &t)) return -1;
    return t.tv_nsec < 0 || t.tv_nsec >= 1000000000 ? -1 : t.tv_sec * 1000000000LL + t.tv_nsec;
}

/* Fast clock reads must land between two system call reads of the same clock. */
static int check_clocks(int rounds) {
    static const int clocks[] = {CLOCK_REALTIME, CLOCK_MONOTONIC, CLOCK_BOOTTIME,
                                 CLOCK_REALTIME_COARSE, CLOCK_MONOTONIC_COARSE,
                                 CLOCK_MONOTONIC_RAW, CLOCK_PROCESS_CPUTIME_ID};
    for (int i = 0; i < rounds; ++i) {
        for (size_t c = 0; c < sizeof(clocks) / sizeof(*clocks); ++c) {
            long long before = clock_ns(clocks[c], 1), fast = clock_ns(clocks[c], 0);
            long long again = clock_ns(clocks[c], 0), after = clock_ns(clocks[c], 1);
            if (before < 0 || fast < before || again < fast || after < again) {
                printf("probe: clock %d: %lld %lld %lld %lld\n",
                       clocks[c], before, fast, again, after);
                return 1;
            }
        }
        struct timeval tv;
        long long before = clock_ns(CLOCK_REALTIME, 1) / 1000;
        if (gettimeofday(&tv, NULL)) return 1;
        long long now = tv.tv_sec * 1000000LL + tv.tv_usec;
        if (now < before || now > clock_ns(CLOCK_REALTIME, 1) / 1000) return 1;
    }
    return 0;
}

static int probe_clocks(void) {
    int status, failed = 0;
    long long previous = 0;
    /* A fast read must not enter the kernel, so many fit in a short time. */
    long long start = now_ns();
    for (int i = 0; i < 100000; ++i) {
        long long t = now_ns();
        failed |= t < previous;
        previous = t;
    }
    printf("probe: clock read %lld ns\n", (now_ns() - start) / 100000);
    failed |= (now_ns() - start) / 100000 > 1500;
    pid_t pids[4];
    for (int i = 0; i < 4; ++i)
        if (!(pids[i] = fork())) _exit(check_clocks(3000));
    usleep(20000);
    failed |= check_clocks(200);
    for (int i = 0; i < 4; ++i)
        failed |= waitpid(pids[i], &status, 0) != pids[i] || status;
    struct timespec set = {.tv_sec = 2000000000};
    failed |= clock_settime(CLOCK_REALTIME, &set) || clock_ns(CLOCK_REALTIME, 0) / 1000000000 != 2000000000;
    failed |= check_clocks(500);
    sleep(3); /* idle, with the timer tick stopped */
    failed |= check_clocks(500);
    return failed;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--bench") && getpid() != 1) {
        benchmark();
        benchmark_traps();
        return 0;
    }
    if (getpid() != 1) return 1;
    struct utsname info;
    uname(&info);
    setbuf(stdout, NULL);
    printf("probe: guest %s %s pid=1\n", info.release, info.machine);
    if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL)) {
        printf("probe: devtmpfs failed: %s\n", strerror(errno));
    } else if (mkdir("/dev/binderfs", 0755) ||
               mount("binder", "/dev/binderfs", "binder", 0, NULL)) {
        printf("probe: binderfs failed: %s\n", strerror(errno));
    } else {
        int failed = probe("/dev/binderfs/binder");
        failed |= probe("/dev/binderfs/hwbinder");
        failed |= probe("/dev/binderfs/vndbinder");
        printf("probe: Binder %s\n", failed ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--jit"))
            printf("probe: JIT %s\n", probe_jit() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--clock"))
            printf("probe: clock %s\n", probe_clocks() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--shm"))
            printf("probe: display %s\n", probe_display() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--bench")) {
            struct sysinfo s;
            if (!sysinfo(&s))
                printf("bench: guest total=%lu free=%lu KiB\n",
                       s.totalram * s.mem_unit / 1024, s.freeram * s.mem_unit / 1024);
            benchmark();
            benchmark_traps();
        }
        if (argc >= 2 && !strcmp(argv[1], "--disk")) {
            if (probe_disk())
                printf("probe: ext4 FAIL: %s\n", strerror(errno));
            else
                printf("probe: ext4 PASS\n");
        }
    }
    reboot(RB_POWER_OFF);
    return 1;
}

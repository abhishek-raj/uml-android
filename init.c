#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/android/binder.h>
#include <linux/bpf.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <linux/futex.h>
#include <linux/userfaultfd.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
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

struct cpu_worker {
    int cpu;
    atomic_uint *ready;
    uint64_t result;
    long long elapsed;
};

static void *compute(void *opaque) {
    struct cpu_worker *worker = opaque;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(worker->cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set)) {
        atomic_fetch_or(worker->ready, 4);
        return NULL;
    }
    atomic_fetch_or(worker->ready, 1u << worker->cpu);
    while (atomic_load(worker->ready) < 3) sched_yield();
    long long start = now_ns();
    uint64_t x = 1;
    for (int i = 0; i < 80000000; ++i) x = x * 6364136223846793005ULL + 1;
    worker->result = x;
    worker->elapsed = now_ns() - start;
    return NULL;
}

static int probe_pair(long long single, uint64_t expected, int processes) {
    struct pair {
        atomic_uint ready;
        struct cpu_worker workers[2];
    };
    struct pair *p = mmap(NULL, sizeof(*p), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 1;
    atomic_init(&p->ready, 0);
    for (int i = 0; i < 2; ++i)
        p->workers[i] = (struct cpu_worker){.cpu = i, .ready = &p->ready};
    pthread_t thread;
    pid_t child = -1;
    if (processes) {
        child = fork();
        if (child < 0) return 1;
        if (!child) {
            compute(&p->workers[1]);
            _exit(0);
        }
    } else if (pthread_create(&thread, NULL, compute, &p->workers[1])) return 1;
    long long start = now_ns();
    compute(&p->workers[0]);
    if (processes) {
        int status;
        if (waitpid(child, &status, 0) != child || status) return 1;
    } else if (pthread_join(thread, NULL)) return 1;
    long long elapsed = now_ns() - start;
    if (atomic_load(&p->ready) != 3 || p->workers[0].result != expected ||
        p->workers[1].result != expected) return 1;
    printf("probe: one worker %lld ms, two %s %lld ms, throughput %.2fx\n",
           single / 1000000, processes ? "processes" : "threads", elapsed / 1000000, 2.0 * single / elapsed);
    return munmap(p, sizeof(*p));
}

static atomic_uint worker_failures;
/* From before anything was pinned, because children inherit that. */
static int guest_cpus;

static void pin_worker(int cpu) {
    cpu_set_t set;
    if (guest_cpus == 1) return;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set)) atomic_fetch_add(&worker_failures, 1);
}

struct mapping_test {
    pthread_barrier_t step;
    volatile unsigned *page;
    atomic_int failed;
};

static _Thread_local volatile int thread_marker;

static void *check_mappings(void *arg) {
    struct mapping_test *test = arg;
    pin_worker(1);
    thread_marker = 234;
    for (unsigned i = 1; i <= 48; i++) {
        pthread_barrier_wait(&test->step);
        if (*test->page != i || thread_marker != 234) atomic_store(&test->failed, 1);
        *test->page = i + 100;
        pthread_barrier_wait(&test->step);
    }
    return NULL;
}

static int thread_mappings(void) {
    struct mapping_test test = {};
    thread_marker = 123;
    test.page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (test.page == MAP_FAILED || pthread_barrier_init(&test.step, NULL, 2)) return 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, check_mappings, &test)) return 1;
    for (unsigned i = 1; i <= 48; i++) {
        void *addr = (void *)test.page;
        if (mmap(addr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                 -1, 0) != addr) {
            perror("probe: fixed remap");
            reboot(RB_POWER_OFF);
            _exit(1);
        }
        if (*test.page) atomic_store(&test.failed, 1);
        *test.page = i;
        pthread_barrier_wait(&test.step);
        pthread_barrier_wait(&test.step);
        if (*test.page != i + 100 || thread_marker != 123) atomic_store(&test.failed, 1);
        if (mprotect(addr, 4096, PROT_NONE)) atomic_store(&test.failed, 1);
    }
    if (pthread_join(thread, NULL)) return 1;
    pthread_barrier_destroy(&test.step);
    munmap((void *)test.page, 4096);
    return atomic_load(&test.failed);
}

struct relay {
    atomic_uint turn;
    atomic_int abort;
};

/* Only userspace atomics between handoffs. A time-sliced stub cannot complete
 * thousands of alternating turns within a few scheduler ticks. */
static void *relay_worker(void *arg) {
    struct relay *r = arg;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(1, &set);
    if (sched_setaffinity(0, sizeof(set), &set)) {
        atomic_store(&r->abort, 1);
        return NULL;
    }
    for (unsigned i = 1; i < 8192; i += 2) {
        while (atomic_load(&r->turn) != i)
            if (atomic_load(&r->abort)) return NULL;
        atomic_store(&r->turn, i + 1);
    }
    return NULL;
}

static int probe_overlap(void) {
    pthread_t thread;
    struct relay r = {};
    if (pthread_create(&thread, NULL, relay_worker, &r)) return 1;
    long long deadline = now_ns() + 1000000000;
    unsigned spins = 0;
    for (unsigned i = 0; i < 8192; i += 2) {
        while (atomic_load(&r.turn) != i) {
            if (atomic_load(&r.abort) || (!(++spins & 65535) && now_ns() >= deadline)) {
                atomic_store(&r.abort, 1);
                goto done;
            }
        }
        atomic_store(&r.turn, i + 1);
    }
done:
    if (pthread_join(thread, NULL)) return 1;
    printf("probe: %u atomic handoffs\n", atomic_load(&r.turn));
    return atomic_load(&r.turn) != 8192;
}

struct revoke {
    volatile unsigned *page;
    atomic_uint running, closed, faulted, stale;
};

static _Thread_local sigjmp_buf revoked;

static void on_revoked(int sig) {
    (void)sig;
    siglongjmp(revoked, 1);
}

/* Reads "closed" before each access, so an access that succeeds afterwards used
 * a mapping that mprotect() had already removed when it returned. */
static void *revoke_worker(void *arg) {
    struct revoke *r = arg;
    pin_worker(1);
    if (sigsetjmp(revoked, 1)) {
        atomic_store(&r->faulted, 1);
        return NULL;
    }
    for (;;) {
        unsigned closed = atomic_load(&r->closed);
        ++*r->page;
        if (closed) atomic_fetch_add(&r->stale, 1);
        atomic_store(&r->running, 1);
    }
}

static int probe_revoke(void) {
    unsigned stale_rounds = 0, stale = 0;
    struct sigaction action = {.sa_handler = on_revoked}, old;
    sigaction(SIGSEGV, &action, &old);
    for (int round = 0; round < 50; ++round) {
        struct revoke r = {};
        r.page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        pthread_t thread;
        if (r.page == MAP_FAILED || pthread_create(&thread, NULL, revoke_worker, &r)) return 1;
        while (!atomic_load(&r.running)) sched_yield();
        if (mprotect((void *)r.page, 4096, PROT_NONE)) return 1;
        atomic_store(&r.closed, 1);
        if (pthread_join(thread, NULL) || !atomic_load(&r.faulted)) return 1;
        stale_rounds += atomic_load(&r.stale) != 0;
        stale += atomic_load(&r.stale);
        munmap((void *)r.page, 4096);
    }
    sigaction(SIGSEGV, &old, NULL);
    printf("probe: revoked page used afterwards in %u of 50 rounds (%u accesses)\n", stale_rounds, stale);
    return stale != 0;
}

static void *spin_worker(void *arg) {
    struct revoke *r = arg;
    pin_worker(1);
    while (!atomic_load(&r->closed)) atomic_store(&r->running, 1);
    return NULL;
}

/* Copy-on-write flushes the old mapping with the page table lock held. */
static int probe_cow_flush(void) {
    enum { PAGES = 64 };
    struct revoke r = {};
    volatile char *p = mmap(NULL, PAGES * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pthread_t thread;
    if (p == MAP_FAILED) return 1;
    for (int i = 0; i < PAGES; ++i) p[i * 4096] = 1;
    if (pthread_create(&thread, NULL, spin_worker, &r)) return 1;
    while (!atomic_load(&r.running)) sched_yield();
    printf("probe: copy-on-write beside a running thread\n");
    pid_t child = fork();
    if (!child) {
        pause();
        _exit(0);
    }
    for (int i = 0; i < PAGES; ++i) p[i * 4096] = 2;
    atomic_store(&r.closed, 1);
    int bad = pthread_join(thread, NULL) || child < 0;
    if (child > 0) bad |= kill(child, SIGKILL) || waitpid(child, NULL, 0) != child;
    printf("probe: copy-on-write flush done\n");
    return bad | munmap((void *)p, PAGES * 4096);
}

static void *count_worker(void *arg) {
    struct revoke *r = arg;
    pin_worker(1);
    while (!atomic_load(&r->closed)) {
        ++*r->page;
        atomic_store(&r->running, 1);
    }
    return NULL;
}

/* fork() write-protects the parent. A sibling that keeps writing through its old
 * mapping would change the child's copy. */
static int probe_fork_snapshot(void) {
    unsigned leaked = 0;
    for (int round = 0; round < 50; ++round) {
        struct revoke r = {};
        r.page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        pthread_t thread;
        int status = 0;
        if (r.page == MAP_FAILED || pthread_create(&thread, NULL, count_worker, &r)) return 1;
        while (!atomic_load(&r.running)) sched_yield();
        pid_t child = fork();
        if (!child) {
            unsigned first = *r.page;
            for (int i = 0; i < 200000; ++i)
                if (*r.page != first) _exit(2);
            _exit(0);
        }
        if (child > 0 && waitpid(child, &status, 0) != child) return 1;
        atomic_store(&r.closed, 1);
        if (child < 0 || pthread_join(thread, NULL) || !WIFEXITED(status)) return 1;
        leaked += WEXITSTATUS(status) != 0;
        munmap((void *)r.page, 4096);
    }
    printf("probe: thread wrote into a forked child in %u of 50 rounds\n", leaked);
    return leaked != 0;
}

static atomic_uint churn_errors, churn_failures, churn_cpus;

/* Every page carries its own value, so a page that is mapped in the wrong place,
 * or that the kernel reused too early, does not read back. */
static void *churn_worker(void *arg) {
    enum { PAGES = 96, WORDS = 4096 / sizeof(unsigned) };
    unsigned seed = (unsigned)(uintptr_t)arg << 24;
    for (unsigned round = 1; round <= 40; ++round) {
        volatile unsigned *p = mmap(NULL, PAGES * 4096, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            atomic_fetch_add(&churn_failures, 1);
            break;
        }
        for (unsigned i = 0; i < PAGES; ++i) {
            if (p[i * WORDS]) atomic_fetch_add(&churn_errors, 1);
            p[i * WORDS] = seed | round << 8 | i;
        }
        if (madvise((void *)(p + 32 * WORDS), 32 * 4096, MADV_DONTNEED) ||
            mprotect((void *)p, 16 * 4096, PROT_READ))
            atomic_fetch_add(&churn_failures, 1);
        for (unsigned i = 0; i < PAGES; ++i)
            if (p[i * WORDS] != (i >= 32 && i < 64 ? 0 : (seed | round << 8 | i)))
                atomic_fetch_add(&churn_errors, 1);
        if (munmap((void *)p, PAGES * 4096)) atomic_fetch_add(&churn_failures, 1);
        atomic_fetch_or(&churn_cpus, 1u << sched_getcpu());
    }
    return NULL;
}

/* The host kills the stub of each child, see android/probe_stub_loss.py. */
static int probe_stub_loss(void) {
    enum { ROUNDS = 30 };
    int status;
    for (int round = 0; round < ROUNDS; ++round) {
        pid_t child = fork();
        if (child < 0) return 1;
        if (!child) {
            pthread_t threads[4];
            for (unsigned i = 0; i < 4; ++i)
                if (pthread_create(&threads[i], NULL, churn_worker, (void *)(uintptr_t)(i + 1))) _exit(1);
            usleep(20000);
            puts("probe: stub loss ready");
            for (unsigned i = 0; i < 1000; ++i) churn_worker((void *)7);
            _exit(0);
        }
        if (waitpid(child, &status, 0) != child || !WIFSIGNALED(status)) return 1;
    }
    printf("probe: %d programs ended after losing their stub\n", ROUNDS);
    return 0;
}

static int probe_churn(void) {
    pthread_t threads[6];
    long long start = now_ns();
    for (unsigned i = 0; i < 6; ++i)
        if (pthread_create(&threads[i], NULL, churn_worker, (void *)(uintptr_t)(i + 1))) return 1;
    for (int i = 0; i < 12; ++i) {
        pid_t child = fork();
        if (!child) _exit(0);
        if (child < 0 || waitpid(child, NULL, 0) != child) return 1;
    }
    for (int i = 0; i < 6; ++i)
        if (pthread_join(threads[i], NULL)) return 1;
    int used = __builtin_popcount(atomic_load(&churn_cpus));
    unsigned wrong = atomic_load(&churn_errors), failed = atomic_load(&churn_failures);
    printf("probe: six threads changing mappings, %u wrong pages, %u failed calls, %d of %d CPUs, %lld ms\n",
           wrong, failed, used, guest_cpus, (now_ns() - start) / 1000000);
    return wrong || failed || used != guest_cpus;
}

static void *touch_worker(void *arg) {
    struct revoke *r = arg;
    pin_worker(1);
    while (!atomic_load(&r->closed)) {
        /* The kernel faults the page in, so this also overlaps where threads share a stub. */
        if (madvise((void *)r->page, 4096, MADV_DONTNEED) || syscall(SYS_getrandom, r->page, 64, 1) != 64)
            atomic_fetch_add(&worker_failures, 1);
        atomic_fetch_add(&r->running, 1);
    }
    return NULL;
}

/* MADV_DONTNEED frees page tables that it emptied. If a sibling faults one back in
 * right then, the other pages that were in it still have to be unmapped. */
static int probe_table_reclaim(void) {
    enum { SIZE = 2 << 20, WORDS = 4096 / sizeof(unsigned) };
    struct revoke r = {};
    unsigned stale = 0, rounds = 0;
    char *area = mmap(NULL, 2 * SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED) return 1;
    volatile unsigned *p = (void *)(((uintptr_t)area + SIZE - 1) & -(uintptr_t)SIZE);
    r.page = p;
    pthread_t thread;
    if (pthread_create(&thread, NULL, touch_worker, &r)) return 1;
    for (int round = 0; round < 100; ++round) {
        for (unsigned i = 1; i < 512; ++i) p[i * WORDS] = i;
        unsigned seen = atomic_load(&r.running);
        while (atomic_load(&r.running) == seen) sched_yield();
        if (madvise((void *)p, SIZE, MADV_DONTNEED)) return 1;
        unsigned bad = 0;
        for (unsigned i = 1; i < 512; ++i) bad += p[i * WORDS] != 0;
        stale += bad;
        rounds += bad != 0;
    }
    atomic_store(&r.closed, 1);
    pthread_join(thread, NULL);
    printf("probe: discarded pages still readable in %u of 100 rounds (%u pages)\n", rounds, stale);
    return stale | munmap(area, 2 * SIZE);
}

struct contended {
    atomic_uint word, lock, running;
    unsigned added, inside, broken, timeouts;
};

static void lock_pi(struct contended *c, unsigned tid) {
    unsigned free = 0;
    if (!atomic_compare_exchange_strong(&c->lock, &free, tid)) {
        struct timespec end;
        clock_gettime(CLOCK_REALTIME, &end);
        end.tv_sec += 3;
        while (syscall(SYS_futex, &c->lock, FUTEX_LOCK_PI, 0, &end, NULL, 0)) {
            if (errno == EAGAIN || errno == EINTR) continue;
            ++c->timeouts;
            return;
        }
    }
    if (c->inside++) ++c->broken;
    --c->inside;
    unsigned own = tid;
    if (!atomic_compare_exchange_strong(&c->lock, &own, 0))
        syscall(SYS_futex, &c->lock, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
}

/* The kernel changes futex words for a program while others change them directly. */
static int probe_futex_atomic(void) {
    /* With one CPU, only the time slices of the two processes overlap. */
    const unsigned adds = guest_cpus > 1 ? 200000 : 20000, locks = adds / 2;
    struct contended *c = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (c == MAP_FAILED) return 1;
    int status;
    pid_t child = fork();
    if (child < 0) return 1;
    pin_worker(!child);
    atomic_fetch_add(&c->running, 1);
    while (atomic_load(&c->running) != 2) sched_yield();
    if (!child) {
        while (atomic_load(&c->running) == 2)
            for (int i = 0; i < 64; ++i, ++c->added) {
                atomic_fetch_add(&c->word, 1 << 20);
                /* Varying gaps, or the cores hand the cache line over in lockstep. */
                for (volatile int gap = i * 4; gap > 0; --gap);
            }
        atomic_store(&c->running, 4);
        for (unsigned i = 0; i < locks && !c->timeouts; ++i) lock_pi(c, getpid());
        _exit(atomic_load(&worker_failures) != 0);
    }
    atomic_uint other = 0;
    unsigned failed = 0;
    for (unsigned i = 0; i < adds; ++i)
        failed += syscall(SYS_futex, &other, FUTEX_WAKE_OP, 0, 0, &c->word,
                          FUTEX_OP(FUTEX_OP_ADD, 1, FUTEX_OP_CMP_EQ, 0)) < 0;
    atomic_store(&c->running, 3);
    while (atomic_load(&c->running) != 4) sched_yield();
    /* The child only adds to the upper bits, and a lost update can be from either side. */
    unsigned word = atomic_load(&c->word);
    unsigned lost = ((adds - word) & 0xfffff) + ((c->added - (word >> 20)) & 0xfff);
    for (unsigned i = 0; i < locks && !c->timeouts; ++i) lock_pi(c, getpid());
    if (waitpid(child, &status, 0) != child) return 1;
    printf("probe: futex operations: at least %u additions lost (peer made %u), %u failed, %u locks broken, %u timed out\n",
           lost, c->added, failed, c->broken, c->timeouts);
    return lost || failed || c->broken || c->timeouts || status || munmap(c, 4096);
}

/* Writing to a private copy of memory without a struct page must neither deadlock nor
 * lose its contents. Returns 0 if the copy still starts with the expected value. */
static int copy_device_page(int fd, off_t address, unsigned expected) {
    volatile unsigned *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, address);
    int status;
    if (p == MAP_FAILED) return 1;
    if (p[0] != expected) return 1;
    pid_t child = fork();
    if (!child) {
        p[1] = 1;
        _exit(p[0] != expected || p[1] != 1);
    }
    return child < 0 || waitpid(child, &status, 0) != child || status || munmap((void *)p, 4096);
}

static int probe_device_copy(void) {
    static _Alignas(4096) volatile unsigned own[1024];
    uint64_t entry = 0;
    own[0] = 0x5a5a;
    mkdir("/proc", 0755);
    if (mount("proc", "/proc", "proc", 0, NULL)) return 1;
    mknod("/dev/mem", S_IFCHR | 0600, makedev(1, 1));
    int fd = open("/dev/mem", O_RDWR), map = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0 || map < 0 ||
        pread(map, &entry, sizeof(entry), (off_t)((uintptr_t)own / 4096 * sizeof(entry))) != sizeof(entry)) {
        printf("probe: no /dev/mem or pagemap: %s\n", strerror(errno));
        return 1;
    }
    uint64_t frame = entry & ((1ULL << 55) - 1);
    /* The second one lies below the RAM, where the kernel has nothing mapped. */
    int bad = !frame || copy_device_page(fd, (off_t)frame * 4096, 0x5a5a) ||
              copy_device_page(fd, 64 << 20, 0);
    close(fd);
    close(map);
    umount("/proc");
    printf("probe: private device memory %s\n", bad ? "FAIL" : "copied");
    return bad || own[1];
}

/* Moving a sparse area over the only mapping of a 1 GiB region frees that region's
 * page tables and builds new ones. The holes must not show the old pages. */
static int probe_mremap_holes(void) {
    enum { PAGES = 512, WORDS = 4096 / sizeof(unsigned) };
    void *target = (void *)0x5000000000;
    unsigned stale = 0;
    for (int round = 0; round < 5; ++round) {
        volatile unsigned *to = mmap(target, PAGES * 4096, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        volatile unsigned *from = mmap(NULL, PAGES * 4096, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (to != target || from == MAP_FAILED) return 1;
        for (int i = 0; i < PAGES; ++i) to[i * WORDS] = 1;
        from[0] = 2;
        if (mremap((void *)from, PAGES * 4096, PAGES * 4096, MREMAP_MAYMOVE | MREMAP_FIXED, target) != target ||
            to[0] != 2)
            return 1;
        for (int i = 1; i < PAGES; ++i) stale += to[i * WORDS] != 0;
        munmap(target, PAGES * 4096);
    }
    printf("probe: %u of %d replaced pages still readable after mremap\n", stale, 5 * (PAGES - 1));
    return stale != 0;
}

static void *volatile bus_address;

static void on_bus_error(int sig, siginfo_t *info, void *context) {
    (void)sig;
    (void)context;
    bus_address = info->si_addr;
    siglongjmp(revoked, 1);
}

/* An atomic access across a 16-byte boundary must raise SIGBUS in the program, with
 * its own address and not that of the last page fault, and must not end it. */
static int probe_sigbus(void) {
    struct sigaction action = {.sa_sigaction = on_bus_error, .sa_flags = SA_SIGINFO}, old;
    static _Alignas(64) char data[128];
    unsigned value;
    sigaction(SIGBUS, &action, &old);
    if (!sigsetjmp(revoked, 1)) {
        __asm__ volatile("ldaxr %w0, [%1]" : "=r"(value) : "r"(data + 14) : "memory");
        puts("probe: misaligned atomic access did not fault");
        return 1;
    }
    sigaction(SIGBUS, &old, NULL);
    printf("probe: SIGBUS delivered, address %s\n", bus_address == data + 14 ? "correct" : "wrong");
    return bus_address != data + 14;
}

/* Both address spaces have the same virtual addresses but distinct private
 * data and independently running peer threads. Exercise teardown and reuse. */
static int probe_forked_threads(void) {
    volatile unsigned *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) return 1;
    *page = 42;
    for (unsigned round = 0; round < 3; ++round) {
        pid_t child = fork();
        if (child < 0) return 1;
        if (!child) {
            if (*page != 42) _exit(1);
            *page = 100 + round;
            _exit(thread_mappings() || probe_overlap() || *page != 100 + round);
        }
        int status;
        int bad = thread_mappings() || *page != 42;
        if (waitpid(child, &status, 0) != child || status || bad || *page != 42) {
            printf("probe: forked thread round %u failed\n", round);
            return 1;
        }
    }
    puts("probe: forked threads and private pages PASS");
    return munmap((void *)page, 4096);
}

static int probe_exec_threads(void) {
    pid_t child = fork();
    if (child < 0) return 1;
    if (!child) {
        execl("/init", "init", "--thread-child", (char *)NULL);
        _exit(127);
    }
    int status;
    if (waitpid(child, &status, 0) != child || status) return 1;
    puts("probe: exec and worker teardown PASS");
    return 0;
}

static int probe_threads(int parallel) {
    cpu_set_t cpus;
    if (sched_getaffinity(0, sizeof(cpus), &cpus)) return 1;
    guest_cpus = CPU_COUNT(&cpus);
    if (guest_cpus > 1) {
        atomic_uint ready = 3;
        struct cpu_worker single = {.cpu = 0, .ready = &ready};
        compute(&single);
        if (!single.elapsed || probe_pair(single.elapsed, single.result, 1) ||
            probe_pair(single.elapsed, single.result, 0))
            return 1;
        /* compute() pinned this thread, and everything started later inherits that. */
        if (sched_setaffinity(0, sizeof(cpus), &cpus)) return 1;
    } else {
        puts("probe: one CPU, throughput not compared");
        if (parallel) return 1;
    }
    int failed = probe_mremap_holes();
    failed |= probe_sigbus();
    failed |= probe_device_copy();
    failed |= probe_futex_atomic();
    if (sched_setaffinity(0, sizeof(cpus), &cpus)) return 1;
    if (failed) return 1;
    /* The workers of these checks run on CPU 1, so this thread must not. */
    pin_worker(0);
    failed = probe_revoke() || probe_cow_flush() || probe_fork_snapshot() || probe_table_reclaim() ||
             (parallel && (probe_overlap() || probe_forked_threads() || probe_exec_threads()));
    if (sched_setaffinity(0, sizeof(cpus), &cpus)) return 1;
    failed = failed || thread_mappings() || probe_churn();
    if (atomic_load(&worker_failures)) puts("probe: a worker failed");
    return failed || atomic_load(&worker_failures);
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

/* ART requires missing-page handling with UFFD_FEATURE_SIGBUS, not just the syscall. */
static int probe_uffd(void) {
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (!pid) {
        int fd = syscall(SYS_userfaultfd, O_CLOEXEC | UFFD_USER_MODE_ONLY);
        struct uffdio_api api = {.api = UFFD_API, .features = UFFD_FEATURE_SIGBUS};
        if (fd < 0 || ioctl(fd, UFFDIO_API, &api) || !(api.features & UFFD_FEATURE_SIGBUS))
            _exit(1);
        long page = sysconf(_SC_PAGESIZE);
        volatile char *p = mmap(NULL, page * 2, PROT_READ | PROT_WRITE,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) _exit(2);
        struct uffdio_register reg = {.range = {.start = (uintptr_t)p, .len = page * 2},
                                      .mode = UFFDIO_REGISTER_MODE_MISSING};
        struct uffdio_zeropage zero = {.range = {.start = (uintptr_t)p, .len = page}};
        if (ioctl(fd, UFFDIO_REGISTER, &reg) || ioctl(fd, UFFDIO_ZEROPAGE, &zero))
            _exit(3);
        if (p[0]) _exit(4);
        p[page] = 1;  /* The unpopulated page must signal SIGBUS. */
        _exit(5);
    }
    int status;
    return waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) || WTERMSIG(status) != SIGBUS;
}

static int probe_ashmem(void) {
    int fd = syscall(SYS_memfd_create, "uml-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    char name[256] = {};
    if (fd < 0 || ftruncate(fd, 4096)) return 1;
    int failed = ioctl(fd, _IO(0x77, 4)) != 4096 ||
                 ioctl(fd, _IOR(0x77, 2, char[256]), name) || strcmp(name, "uml-test") ||
                 ioctl(fd, _IOW(0x77, 5, unsigned long), PROT_READ) ||
                 ioctl(fd, _IO(0x77, 6)) != (PROT_READ | PROT_EXEC) ||
                 ioctl(fd, _IOW(0x77, 5, unsigned long), PROT_READ | PROT_WRITE) != -1 ||
                 errno != EINVAL;
    close(fd);
    return failed;
}

/* Android 16's NetBpfLoad requires native code, not just interpreter support. */
static int probe_bpf(void) {
    mkdir("/proc", 0555);
    if (mount("proc", "/proc", "proc", 0, NULL)) return 1;
    int enable = open("/proc/sys/net/core/bpf_jit_enable", O_WRONLY);
    if (enable < 0 || write(enable, "1", 1) != 1 || close(enable)) {
        perror("probe: enable BPF JIT");
        return 1;
    }
    const struct bpf_insn insns[] = {
        {.code = BPF_JMP | BPF_CALL, .imm = BPF_FUNC_get_smp_processor_id},
        {.code = BPF_ALU64 | BPF_ADD | BPF_K, .dst_reg = BPF_REG_0, .imm = 42},
        {.code = BPF_JMP | BPF_EXIT},
    };
    union bpf_attr load = {
        .prog_type = BPF_PROG_TYPE_SOCKET_FILTER,
        .insns = (uintptr_t)insns, .insn_cnt = sizeof(insns) / sizeof(insns[0]),
        .license = (uintptr_t)"GPL",
    };
    int fd = syscall(SYS_bpf, BPF_PROG_LOAD, &load, sizeof(load));
    if (fd < 0) {
        perror("probe: load BPF");
        return 1;
    }
    struct bpf_prog_info info = {};
    union bpf_attr query = {.info = {.bpf_fd = fd, .info_len = sizeof(info), .info = (uintptr_t)&info}};
    unsigned char packet[64] = {};
    union bpf_attr run = {.test = {.prog_fd = fd, .data_in = (uintptr_t)packet,
                                   .data_size_in = sizeof(packet), .repeat = 1}};
    /* The tiny initramfs has no sysfs for libc's online CPU count. */
    cpu_set_t allowed;
    CPU_ZERO(&allowed);
    int failed = sched_getaffinity(0, sizeof(allowed), &allowed) ||
                 syscall(SYS_bpf, BPF_OBJ_GET_INFO_BY_FD, &query, sizeof(query)) ||
                 !info.jited_prog_len || syscall(SYS_bpf, BPF_PROG_TEST_RUN, &run, sizeof(run)) ||
                 run.test.retval < 42 || run.test.retval - 42 >= CPU_SETSIZE ||
                 !CPU_ISSET(run.test.retval - 42, &allowed);
    printf("probe: BPF native bytes=%u result=%u\n", info.jited_prog_len, run.test.retval);
    close(fd);
    return failed;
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

static int probe_input(void) {
    static const char *expected[] = {"down 2 3 0", "move 4 5 2", "up 4 5 3", "HOME"};
    int fd = open("/dev/uml-input", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    for (int i = 0; i < 4; ++i) {
        char text[64];
        ssize_t n = read(fd, text, sizeof(text));
        if (n != (ssize_t)strlen(expected[i]) || memcmp(text, expected[i], n)) {
            close(fd);
            return 1;
        }
    }
    close(fd);
    return 0;
}

static int probe_keyboard(void) {
    int keyboard = -1, touch = -1, mouse = -1;
    for (int i = 0; i < 16; ++i) {
        char path[64], name[64] = {};
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);
        if (!strcmp(name, "UML keyboard")) keyboard = fd;
        else if (!strcmp(name, "UML mouse")) mouse = fd;
        else if (!strcmp(name, "UML touchscreen")) touch = fd;
        else close(fd);
    }
    struct input_absinfo x, y;
    if (keyboard < 0 || mouse < 0 || touch < 0 || ioctl(touch, EVIOCGABS(ABS_MT_POSITION_X), &x) ||
        ioctl(touch, EVIOCGABS(ABS_MT_POSITION_Y), &y) || x.maximum != 1279 || y.maximum != 719)
        return 1;
    printf("probe: keyboard ready\n");
    struct pollfd p = {keyboard, POLLIN, 0};
    const int codes[] = {KEY_LEFTSHIFT, KEY_A, KEY_A, KEY_LEFTSHIFT};
    for (int i = 0; i < 4;) {
        struct input_event event;
        if (poll(&p, 1, 2000) != 1 || read(keyboard, &event, sizeof(event)) != sizeof(event)) return 1;
        if (event.type != EV_KEY) continue;
        if (event.code != codes[i] || event.value != (i < 2)) return 1;
        ++i;
    }
    p.fd = mouse;
    const int types[] = {EV_ABS, EV_ABS, EV_KEY, EV_KEY, EV_REL, EV_REL, EV_KEY, EV_KEY};
    const int buttons[] = {ABS_X, ABS_Y, BTN_LEFT, BTN_RIGHT, REL_HWHEEL, REL_WHEEL, BTN_LEFT, BTN_RIGHT};
    const int values[] = {1279, 333, 1, 1, -2, 1, 0, 0};
    for (int i = 0; i < 8;) {
        struct input_event event;
        if (poll(&p, 1, 2000) != 1 || read(mouse, &event, sizeof(event)) != sizeof(event)) return 1;
        if (event.type == EV_SYN) continue;
        if (event.type != types[i] || event.code != buttons[i] || event.value != values[i]) return 1;
        ++i;
    }
    close(mouse);
    close(keyboard);
    close(touch);
    return 0;
}

static int probe_events(void) {
    static unsigned char pixels[480 * 800 * 4];
    int video = open("/dev/uml-display", O_RDWR | O_CLOEXEC);
    int input = open("/dev/uml-input", O_RDONLY | O_CLOEXEC);
    unsigned char mode;
    char key[64];
    if (video < 0 || input < 0 || read(video, &mode, 1) != 1 || mode != 2) return 1;
    for (int i = 1; i <= 5; ++i) {
        memset(pixels, i, sizeof(pixels));
        if (write(video, pixels, sizeof(pixels)) != sizeof(pixels)) return 1;
        if (i == 1 || i == 4) {
            printf("probe: sent %d\n", i);
            if (read(input, key, sizeof(key)) != 4 || memcmp(key, "HOME", 4)) return 1;
        }
    }
    close(video);
    close(input);
    return 0;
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

enum { MEM_PAGES = 6000 };

static uint64_t stamp(size_t page, uint64_t salt) {
    return (page + 1) * 0x9e3779b97f4a7c15ULL ^ salt;
}

static void fill(char *p, size_t from, size_t to, uint64_t salt) {
    for (size_t i = from; i < to; ++i) {
        *(uint64_t *)(p + i * 4096) = stamp(i, salt);
        *(uint64_t *)(p + i * 4096 + 4088) = ~stamp(i, salt);
    }
}

static int verify(const char *what, const char *p, size_t from, size_t to, size_t index, uint64_t salt) {
    for (size_t i = from; i < to; ++i) {
        uint64_t want = stamp(i - from + index, salt);
        if (*(uint64_t *)(p + i * 4096) != want || *(uint64_t *)(p + i * 4096 + 4088) != ~want) {
            printf("probe: %s: wrong data in page %zu\n", what, i);
            return 1;
        }
    }
    return 0;
}

static long faults(void) {
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_minflt;
}

/* One process writes a shared file mapping while another splits its folios. */
static int probe_truncate(void) {
    enum { KEEP = 1001, TOTAL = 2048 };
    int status, stop[2], bad = 0;
    int fd = open("/mnt/shared", O_CREAT | O_TRUNC | O_RDWR, 0600);
    int drop = open("/proc/sys/vm/drop_caches", O_WRONLY);
    if (fd < 0 || drop < 0 || pipe2(stop, O_NONBLOCK) || ftruncate(fd, TOTAL * 4096L)) return 1;
    char *p = mmap(NULL, TOTAL * 4096UL, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return 1;
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (!pid) {
        char byte;
        for (uint64_t round = 100; read(stop[0], &byte, 1) != 1; ++round) {
            fill(p, 0, KEEP, round);
            if (verify("shared", p, 0, KEEP, 0, round)) _exit(1);
        }
        fill(p, 0, KEEP, 7);
        _exit(0);
    }
    long long end = now_ns() + 6000000000LL;
    for (int i = 0; now_ns() < end; ++i) {
        fill(p, KEEP + 1, TOTAL, 8);
        bad |= ftruncate(fd, (KEEP + i % 13) * 4096L + i * 7 + 1);
        bad |= ftruncate(fd, TOTAL * 4096L);
        for (int page = KEEP + 14; page < TOTAL; page += 61) bad |= p[page * 4096L] != 0;
        if (i % 5 == 0) bad |= fsync(fd) || write(drop, "3", 1) != 1;
    }
    bad |= write(stop[1], "x", 1) != 1 || waitpid(pid, &status, 0) != pid || status;
    munmap(p, TOTAL * 4096UL);
    close(fd);
    close(drop);
    bad |= umount("/mnt") || mount("/dev/ubda", "/mnt", "ext4", 0, NULL);
    fd = open("/mnt/shared", O_RDONLY);
    p = mmap(NULL, TOTAL * 4096UL, PROT_READ, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) return 1;
    bad |= verify("shared after remount", p, 0, KEEP, 0, 7);
    munmap(p, TOTAL * 4096UL);
    close(fd);
    printf("probe: concurrent truncate %s\n", bad ? "FAIL" : "PASS");
    return bad;
}

/* This initramfs has no disks attached. Exercise compressed swap and swap-in
 * directly, without allocating enough memory to trigger an OOM. */
static int probe_zram(void) {
    enum { PAGES = 2048, BYTES = PAGES * 4096 };
    if (mkdir("/sys", 0755) || mount("sysfs", "/sys", "sysfs", 0, NULL)) return 1;
    int size = open("/sys/block/zram0/disksize", O_WRONLY);
    if (size < 0 || write(size, "16M", 3) != 3) return 1;
    close(size);
    int fd = open("/dev/zram0", O_RDWR | O_CLOEXEC);
    if (fd < 0) return 1;
    uint32_t header[1024] = {0};
    header[256] = 1; /* Linux swap header version and last page. */
    header[257] = 4095;
    memcpy((char *)header + 4096 - 10, "SWAPSPACE2", 10);
    if (write(fd, header, sizeof(header)) != sizeof(header) || fsync(fd)) return 1;
    close(fd);
    if (syscall(SYS_swapon, "/dev/zram0", 0)) return 1;
    char *p = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 1;
    fill(p, 0, PAGES, 9);
    if (madvise(p, BYTES, MADV_PAGEOUT)) return 1;
    struct sysinfo info;
    if (sysinfo(&info) || info.totalswap <= info.freeswap) return 1;
    FILE *stats = fopen("/sys/block/zram0/mm_stat", "r");
    unsigned long original, compressed, used;
    if (!stats || fscanf(stats, "%lu %lu %lu", &original, &compressed, &used) != 3) return 1;
    fclose(stats);
    printf("probe: zram %lu KiB stored in %lu KiB (%lu KiB compressed)\n",
           original / 1024, used / 1024, compressed / 1024);
    if (!compressed || used >= original) return 1;
    int bad = verify("swap-in", p, 0, PAGES, 0, 9);
    munmap(p, BYTES);
    return bad || syscall(SYS_swapoff, "/dev/zram0");
}

static int observed(int fd, char step) {
    struct pollfd ready = {fd, POLLIN, 0};
    char line[8];
    return poll(&ready, 1, 10000) == 1 && read(fd, line, sizeof(line)) == 2 && line[0] == step;
}

/* Leave live pages on either side of a disposable working set. */
static int probe_reclaim(void) {
    enum { PAGES = 12288, GUARD = 512 };
    int control = open("/dev/ttyS0", O_RDWR | O_NOCTTY);
    if (control < 0) return 1;
    size_t size = PAGES * 4096UL;
    char *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 1;
    fill(p, 0, PAGES, 7);
    printf("probe: working set allocated\n");
    if (!observed(control, '1')) return 1;
    if (madvise(p + GUARD * 4096, (PAGES - 2 * GUARD) * 4096, MADV_DONTNEED)) return 1;
    printf("probe: working set released\n");
    if (!observed(control, '2')) return 1;
    if (verify("lower guard", p, 0, GUARD, 0, 7) ||
        verify("upper guard", p, PAGES - GUARD, PAGES, PAGES - GUARD, 7)) return 1;
    for (size_t i = GUARD; i < PAGES - GUARD; i++)
        if (*(uint64_t *)(p + i * 4096)) return 1;
    fill(p, 0, PAGES, 8);
    printf("probe: working set reused\n");
    if (!observed(control, '3')) return 1;
    close(control);
    int bad = verify("reused", p, 0, PAGES, 0, 8);
    munmap(p, size);
    return bad;
}

/* Every page carries its own stamp, so mapping the wrong page is caught. */
static int probe_memory(void) {
    size_t size = MEM_PAGES * 4096UL;
    int status, bad = 0;
    long before = faults();
    char *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return 1;
    fill(p, 0, MEM_PAGES, 1);
    printf("probe: %ld faults for %d anonymous pages\n", faults() - before, MEM_PAGES);
    bad |= verify("anonymous", p, 0, MEM_PAGES, 0, 1);

    pid_t pid = fork();
    if (!pid) {
        fill(p, 1000, 3000, 2);
        _exit(verify("child", p, 0, 1000, 0, 1) || verify("child copy", p, 1000, 3000, 1000, 2) ||
              verify("child", p, 3000, MEM_PAGES, 3000, 1));
    }
    fill(p, 2001, 4003, 3);
    bad |= waitpid(pid, &status, 0) != pid || status;
    bad |= verify("parent", p, 0, 2001, 0, 1) || verify("parent copy", p, 2001, 4003, 2001, 3) ||
           verify("parent", p, 4003, MEM_PAGES, 4003, 1);

    /* Split folios at odd boundaries. */
    for (size_t i = 5; i + 40 < 2000; i += 37) {
        bad |= mprotect(p + i * 4096, 3 * 4096, PROT_READ);
        bad |= madvise(p + (i + 7) * 4096, 4096, MADV_DONTNEED);
        bad |= *(uint64_t *)(p + (i + 7) * 4096) != 0;
        fill(p, i + 7, i + 8, 1);
    }
    bad |= verify("split", p, 0, 2001, 0, 1);
    char *q = mremap(p + 4003 * 4096UL, 999 * 4096UL, 999 * 4096UL, MREMAP_MAYMOVE | MREMAP_FIXED, p);
    bad |= q != p || verify("moved", p, 0, 999, 4003, 1) || verify("after move", p, 999, 2001, 999, 1);
    munmap(p, size);

    if (mkdir("/mnt", 0755) || mount("/dev/ubda", "/mnt", "ext4", 0, NULL)) return 1;
    int fd = open("/mnt/memory", O_CREAT | O_TRUNC | O_RDWR, 0600);
    char page[4096] = {0};
    for (size_t i = 0; i < MEM_PAGES; ++i) {
        fill(page - i * 4096, i, i + 1, 4);
        if (write(fd, page, sizeof(page)) != sizeof(page)) return 1;
    }
    for (int round = 0; round < 3; ++round) {
        fsync(fd);
        int drop = open("/proc/sys/vm/drop_caches", O_WRONLY);
        if (drop < 0 || write(drop, "3", 1) != 1) return 1;
        close(drop);
        before = faults();
        char *f = mmap(NULL, size, PROT_READ | PROT_WRITE, round == 1 ? MAP_SHARED : MAP_PRIVATE, fd, 0);
        if (f == MAP_FAILED) return 1;
        bad |= verify("file", f, 0, MEM_PAGES, 0, 4);
        printf("probe: %ld faults for %d file pages\n", faults() - before, MEM_PAGES);
        fill(f, 1501, 1700, round == 1 ? 4 : 5);
        bad |= verify("file copy", f, 1501, 1700, 1501, round == 1 ? 4 : 5) ||
               verify("file rest", f, 1700, MEM_PAGES, 1700, 4);
        munmap(f, size);
    }
    close(fd);
    bad |= probe_truncate();
    return bad | (umount("/mnt") != 0);
}

int gpu_guest(int quick);

/* A child, because the shared drawing code exits on failure. */
static int probe_gpu(int quick) {
    int status;
    pid_t pid = fork();
    if (!pid) _exit(gpu_guest(quick));
    return pid < 0 || waitpid(pid, &status, 0) != pid || status;
}

/*
 * Uses more separate pages than the host allows mappings in one process (65530).
 * Unwritten pages all share one zero page, so each needs its own mapping.
 */
static int probe_maps(void) {
    enum { PAGES = 100000, STEP = 10 };
    int bad = 0, status;
    char *p = mmap(NULL, PAGES * 4096UL, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return 1;
    for (int round = 0; round < 3; ++round) {
        long long start = now_ns();
        for (size_t i = 0; i < PAGES; ++i) {
            volatile uint64_t *word = (void *)(p + i * 4096);
            bad += *word != (round && i % STEP == 0 ? stamp(i, round - 1) : 0);
            if (i % STEP == 0) *word = stamp(i, round);
        }
        printf("probe: maps round %d: %lld ms\n", round, (now_ns() - start) / 1000000);
    }
    /* A child starts with all of them at once, and its writes must stay private. */
    pid_t pid = fork();
    if (!pid) {
        for (size_t i = 0; i < PAGES; i += STEP) {
            bad += *(uint64_t *)(p + i * 4096) != stamp(i, 2);
            *(uint64_t *)(p + i * 4096) = 0;
        }
        _exit(bad != 0);
    }
    if (pid < 0 || waitpid(pid, &status, 0) != pid || status) return 1;
    for (size_t i = 0; i < PAGES; i += STEP) bad += *(uint64_t *)(p + i * 4096) != stamp(i, 2);
    /* A page that was just in use must fault once it is removed. */
    pid = fork();
    if (!pid) {
        for (size_t i = 0; i < PAGES; ++i) *(volatile char *)(p + i * 4096);
        if (munmap(p, PAGES * 4096UL)) _exit(1);
        *(volatile char *)(p + (PAGES - 10) * 4096UL);
        _exit(0);
    }
    return bad || pid < 0 || waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) ||
           WTERMSIG(status) != SIGSEGV;
}

/* Boots this kernel again as a program, passing any further options to its probe. */
static int probe_nested(char **options) {
    static char *args[17] = {"/vmlinux", "mem=128M", "uml_dir=/dev/shm", "ncpus=2", "seccomp=on",
                             "stub_exe=/stub", "initrd=/init.cpio", "rdinit=/init", "con=null",
                             "con0=null,fd:1", "ssl=null", "panic=1", "--"};
    for (int i = 0; options[i] && i < 3; ++i) args[13 + i] = options[i];
    mkdir("/proc", 0555);
    mkdir("/dev/shm", 0700);
    if (mount("proc", "/proc", "proc", 0, NULL) || mount("tmpfs", "/dev/shm", "tmpfs", 0, NULL))
        return 1;
    pid_t pid = fork();
    if (!pid) {
        execv(args[0], args);
        _exit(127);
    }
    int status;
    return pid < 0 || waitpid(pid, &status, 0) != pid || status;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--thread-child") && getpid() != 1) {
        setbuf(stdout, NULL);
        return thread_mappings() || probe_overlap();
    }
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
        if (argc >= 2 && !strcmp(argv[1], "--stub-loss"))
            printf("probe: stub loss %s\n", probe_stub_loss() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--threads"))
            printf("probe: threads %s\n", probe_threads(argc > 2 && !strcmp(argv[2], "--parallel"))
                    ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--uffd"))
            printf("probe: userfaultfd %s\n", probe_uffd() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--maps"))
            printf("probe: maps %s\n", probe_maps() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--nested"))
            printf("probe: nested %s\n", probe_nested(argv + 2) ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--gpu"))
            printf("probe: gpu %s\n", probe_gpu(argc > 2 && !strcmp(argv[2], "--quick")) ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--ashmem"))
            printf("probe: ashmem %s\n", probe_ashmem() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--bpf"))
            printf("probe: BPF %s\n", probe_bpf() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--jit"))
            printf("probe: JIT %s\n", probe_jit() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--reclaim"))
            printf("probe: reclaim %s\n", probe_reclaim() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--zram"))
            printf("probe: zram %s\n", probe_zram() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--memory")) {
            mkdir("/proc", 0555);
            mount("proc", "/proc", "proc", 0, NULL);
            printf("probe: memory %s\n", probe_memory() ? "FAIL" : "PASS");
        }
        if (argc >= 2 && !strcmp(argv[1], "--clock"))
            printf("probe: clock %s\n", probe_clocks() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--shm")) {
            printf("probe: display %s\n", probe_display() ? "FAIL" : "PASS");
            printf("probe: input %s\n", probe_input() ? "FAIL" : "PASS");
        }
        if (argc >= 2 && !strcmp(argv[1], "--events"))
            printf("probe: events %s\n", probe_events() ? "FAIL" : "PASS");
        if (argc >= 2 && !strcmp(argv[1], "--keyboard"))
            printf("probe: keyboard %s\n", probe_keyboard() ? "FAIL" : "PASS");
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

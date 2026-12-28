/* Run a command as an older host would: oldhost [--trap] COMMAND...
 * System calls newer than Linux 4.19 return ENOSYS. With --trap,
 * close_range() raises SIGSYS instead, as a strict app sandbox does. */
#include <errno.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int trap = argc > 1 && !strcmp(argv[1], "--trap");
    if (argc < 2 + trap) {
        fprintf(stderr, "usage: %s [--trap] COMMAND...\n", argv[0]);
        return 2;
    }
    struct sock_filter code[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 436, 2, 0),
        /* 293 (rseq) is the last arm64 system call in 4.19. */
        BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, 293, 2, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, trap ? SECCOMP_RET_TRAP : SECCOMP_RET_ERRNO | ENOSYS),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
    };
    struct sock_fprog prog = {sizeof(code) / sizeof(*code), code};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
        prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog)) {
        perror("seccomp");
        return 1;
    }
    execvp(argv[1 + trap], argv + 1 + trap);
    perror(argv[1 + trap]);
    return 127;
}

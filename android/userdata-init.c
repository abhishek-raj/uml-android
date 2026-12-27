#include <stdio.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>

// PID 1 on persistent boots only. Never start Android with an ephemeral
// /data if the requested volume is missing or cannot be mounted.
int main(int argc, char **argv) {
    if (getpid() != 1 || argc < 1) return 1;
    if (mount("/dev/ubdb", "/data", "ext4", MS_NOSUID | MS_NODEV | MS_NOATIME, NULL) ||
        chown("/data", 1000, 1000) || chmod("/data", 0771)) {
        perror("uml-android: cannot mount persistent /data");
    } else {
        printf("uml-android: persistent /data mounted (%s)\n",
               access("/data/system/packages.xml", F_OK) == 0 ? "existing" : "new");
        fflush(stdout);
        argv[0] = "/init";
        execv(argv[0], argv);
        perror("uml-android: exec /init");
        umount("/data");
    }
    reboot(RB_POWER_OFF);
    return 1;
}

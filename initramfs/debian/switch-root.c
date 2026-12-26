// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const mounts[] = { "/proc", "/sys", "/dev", "/run" };
static const char systemd[] = "/usr/lib/systemd/systemd";
static int kmsg;

static void rescue(const char *step, int error)
{
    char message[256];

    snprintf(message, sizeof(message), "%s: %s", step, strerror(error));
    if (kmsg >= 0)
        dprintf(kmsg, "<3>sky-init: %s\n", message);
    execl("/run/sky-rescue/busybox", "busybox", "sh",
          "/run/sky-rescue/rescue", message, (char *)NULL);
    dprintf(STDERR_FILENO, "sky-init: cannot start rescue: %s\n", strerror(errno));
    for (;;)
        pause();
}

int main(int argc, char **argv)
{
    size_t moved = 0;
    char destination[4096];
    struct stat status;
    int error;
    const char *step;

    kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (argc != 2 || getpid() != 1)
        rescue("switch-root requires PID 1 and a target", EINVAL);

    // Reject a damaged layout before moving any live mount.
    for (size_t i = 0; i < sizeof(mounts) / sizeof(mounts[0]); i++) {
        snprintf(destination, sizeof(destination), "%s%s", argv[1], mounts[i]);
        if (lstat(destination, &status) < 0)
            rescue(destination, errno);
        if (!S_ISDIR(status.st_mode))
            rescue(destination, ENOTDIR);
    }
    if (chdir(argv[1]) < 0)
        rescue("enter Debian root", errno);

    step = "move API filesystems";
    for (; moved < sizeof(mounts) / sizeof(mounts[0]); moved++) {
        if (mount(mounts[moved], mounts[moved] + 1, NULL, MS_MOVE, NULL) < 0)
            goto rollback;
    }
    step = "move Debian root";
    if (mount(".", "/", NULL, MS_MOVE, NULL) < 0)
        goto rollback;

    // /run (including the independent rescue shell) has moved with the root.
    if (chroot(".") < 0 || chdir("/") < 0)
        rescue("enter moved Debian root", errno);
    setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
    execl(systemd, "/sbin/init", (char *)NULL);
    rescue("execute systemd", errno);

rollback:
    error = errno;
    while (moved > 0) {
        moved--;
        if (mount(mounts[moved] + 1, mounts[moved], NULL, MS_MOVE, NULL) < 0 &&
            kmsg >= 0)
            dprintf(kmsg, "<3>sky-init: cannot restore %s: %s\n",
                    mounts[moved], strerror(errno));
    }
    chdir("/");
    rescue(step, error);
    return 1;
}

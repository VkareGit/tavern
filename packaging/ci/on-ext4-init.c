// SPDX-License-Identifier: GPL-3.0-or-later
// The first and only program of the virtual machine packaging/ci/on-ext4
// starts: it puts together a root from what the host shares read-only
// (virtiofs: /usr, /etc and the repository), gives it a /tmp on the ext4
// disk, runs the command named on the kernel command line as the user and
// group named there, prints its exit status and powers the machine off.
// Built statically by on-ext4. Mount and reboot calls: mount(2), reboot(2)
// (https://man7.org/linux/man-pages/man2/mount.2.html,
// https://man7.org/linux/man-pages/man2/reboot.2.html).
#define _GNU_SOURCE
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failed;

static void mountOrSay(const char *source, const char *target, const char *type, unsigned long flags, const char *data)
{
    if (mount(source, target, type, flags, data) != 0) {
        fprintf(stderr, "on-ext4: cannot mount %s on %s: %m\n", source, target);
        failed = 1;
    }
}

// The value of NAME=... on the kernel command line, at most size-1 bytes.
static void argument(const char *line, const char *name, char *value, size_t size)
{
    value[0] = '\0';
    const size_t length = strlen(name);
    for (const char *at = line; (at = strstr(at, name)) != NULL; at += length) {
        if ((at == line || at[-1] == ' ') && at[length] == '=') {
            const char *start = at + length + 1;
            const size_t n = strcspn(start, " \n");
            snprintf(value, size, "%.*s", (int)(n < size ? n : size - 1), start);
            return;
        }
    }
}

int main(void)
{
    mkdir("/proc", 0755);
    mkdir("/dev", 0755);
    mountOrSay("proc", "/proc", "proc", 0, NULL);
    mountOrSay("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    char line[4096] = "";
    FILE *cmdline = fopen("/proc/cmdline", "r");
    if (cmdline) {
        if (!fgets(line, sizeof line, cmdline))
            line[0] = '\0';
        fclose(cmdline);
    }
    char repo[1024], script[1200], uid[16], gid[16];
    argument(line, "repo", repo, sizeof repo);
    argument(line, "script", script, sizeof script);
    argument(line, "uid", uid, sizeof uid);
    argument(line, "gid", gid, sizeof gid);

    // The new root: a tmpfs with the host's /usr and /etc, the usual links
    // of a merged /usr, and the repository at its own path.
    mkdir("/root.new", 0755);
    mountOrSay("tmpfs", "/root.new", "tmpfs", 0, "mode=0755");
    const char *dirs[] = {"/root.new/usr", "/root.new/etc", "/root.new/proc", "/root.new/dev", "/root.new/sys",
                          "/root.new/run", "/root.new/tmp", "/root.new/var", "/root.new/var/tmp"};
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; ++i)
        mkdir(dirs[i], 0755);
    const char *links[][2] = {{"usr/bin", "/root.new/bin"}, {"usr/bin", "/root.new/sbin"}, {"usr/lib", "/root.new/lib"}, {"usr/lib", "/root.new/lib64"}};
    for (size_t i = 0; i < sizeof links / sizeof *links; ++i)
        symlink(links[i][0], links[i][1]);
    char repoTarget[1100];
    snprintf(repoTarget, sizeof repoTarget, "/root.new%s", repo);
    for (char *slash = repoTarget + strlen("/root.new") + 1; (slash = strchr(slash, '/')) != NULL; ++slash) {
        *slash = '\0';
        mkdir(repoTarget, 0755);
        *slash = '/';
    }
    mkdir(repoTarget, 0755);
    mountOrSay("usr", "/root.new/usr", "virtiofs", MS_RDONLY, NULL);
    mountOrSay("etc", "/root.new/etc", "virtiofs", MS_RDONLY, NULL);
    mountOrSay("repo", repoTarget, "virtiofs", MS_RDONLY, NULL);
    mountOrSay("/dev/vda", "/root.new/tmp", "ext4", 0, NULL);
    chmod("/root.new/tmp", 01777);
    mountOrSay("proc", "/root.new/proc", "proc", 0, NULL);
    mountOrSay("devtmpfs", "/root.new/dev", "devtmpfs", 0, NULL);
    mountOrSay("sysfs", "/root.new/sys", "sysfs", 0, NULL);
    mkdir("/root.new/dev/shm", 01777);
    mountOrSay("tmpfs", "/root.new/dev/shm", "tmpfs", 0, "mode=1777");
    mountOrSay("tmpfs", "/root.new/run", "tmpfs", 0, "mode=0755");

    int status = 127;
    if (!failed) {
        const pid_t child = fork();
        if (child == 0) {
            if (chroot("/root.new") != 0 || chdir("/tmp") != 0) {
                perror("on-ext4: chroot");
                _exit(127);
            }
            const gid_t group = (gid_t)strtoul(gid, NULL, 10);
            const uid_t user = (uid_t)strtoul(uid, NULL, 10);
            if (setgroups(0, NULL) != 0 || setgid(group) != 0 || setuid(user) != 0) {
                perror("on-ext4: cannot become the user");
                _exit(127);
            }
            mkdir("/tmp/home", 0700);
            mkdir("/tmp/run", 0700);
            clearenv();
            setenv("HOME", "/tmp/home", 1);
            setenv("XDG_RUNTIME_DIR", "/tmp/run", 1);
            setenv("PATH", "/usr/local/bin:/usr/bin", 1);
            setenv("LANG", "C.UTF-8", 1);
            setenv("QT_QPA_PLATFORM", "offscreen", 1);
            execl("/bin/sh", "sh", script, (char *)NULL);
            perror("on-ext4: cannot run the command");
            _exit(127);
        }
        int raw = 0;
        if (child > 0 && waitpid(child, &raw, 0) == child)
            status = WIFEXITED(raw) ? WEXITSTATUS(raw) : 128 + WTERMSIG(raw);
    }
    printf("on-ext4: exit status %d\n", status);
    fflush(stdout);
    sync();
    reboot(RB_POWER_OFF);
    return 0;
}

// Stage an explicitly approved USB test host and collect the local registry in RAM.
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define APPROVAL "hakios-lockdown-approval.plist"
#define CAPTURE "uicache-inventory.txt"
#define STAGING ".uicache-inventory.tmp"

static int capture(int dir)
{
    int output = openat(dir, STAGING, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (output < 0)
        return -1;
    pid_t child = fork();
    if (child == 0) {
        if (dup2(output, STDOUT_FILENO) >= 0)
            execl("/var/jb/usr/bin/uicache", "uicache", "-l", (char *)NULL);
        _exit(127);
    }
    int status = 0;
    struct stat st;
    int result = -1;
    if (child > 0 && waitpid(child, &status, 0) == child &&
        WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
        fstat(output, &st) == 0 && st.st_size > 0)
        result = renameat(dir, STAGING, dir, CAPTURE);
    close(output);
    unlinkat(dir, STAGING, 0);
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;

    struct statfs fs;
    int parent = open("/private/var/tmp", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0 || fstatfs(parent, &fs) != 0 || strcmp(fs.f_fstypename, "ramfs") != 0)
        return 1;

    unsigned char policy[4096];
    int input = open(argv[1], O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (input < 0)
        return 1;
    ssize_t size = read(input, policy, sizeof(policy));
    close(input);
    if (size <= 0 || (size_t)size == sizeof(policy))
        return 1;

    int approval = openat(parent, APPROVAL, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (approval < 0)
        return 1;
    if (write(approval, policy, size) != size) {
        unlinkat(parent, APPROVAL, 0);
        return 1;
    }
    close(approval);

    if (mkdirat(parent, "hakios-afc", 0700) != 0 && errno != EEXIST)
        return 1;
    int dir = openat(parent, "hakios-afc", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (dir < 0 || fstatfs(dir, &fs) != 0 || strcmp(fs.f_fstypename, "ramfs") != 0 ||
        fstat(dir, &st) != 0 || st.st_uid != 0 || (st.st_mode & 077) != 0)
        return 1;
    close(parent);

    // Refresh while the first-boot jobs register applications and rootless bundles.
    int result = 1;
    sleep(35);
    for (int attempt = 0; attempt < 8; attempt++) {
        if (attempt != 0)
            sleep(8);
        if (capture(dir) == 0)
            result = 0;
    }
    close(dir);
    return result;
}

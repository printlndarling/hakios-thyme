/* QEMU process 1 for the RAMFS archive round trip. */
#include "mini.h"

static const char archive[] = "/archive/data.store";
static uint8_t expected[768 * 1024], actual[768 * 1024];

static void
require(int ok, const char *what)
{
	if (!ok) {
		printf("var_store_test: FAILED %s: errno %d\n", what, errno);
		_exit(1);
	}
}

static void
store(const char *mode, int expected_status)
{
	int status = 0;
	pid_t pid = fork();
	require(pid >= 0, "fork var_store");
	if (pid == 0) {
		char *args[] = { "var_store", (char *)mode, (char *)archive, NULL };
		execve("/sbin/var_store", args, environ);
		_exit(127);
	}
	require(wait4(pid, &status, 0, NULL) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == expected_status, mode);
}

static void
attrs(int restoring)
{
	char name[128];
	const struct {
		const char *path;
		const char *name;
		size_t bytes;
	} fixtures[] = {
		{ "/private/var/file", "com.hakios.big", sizeof(expected) },
		{ "/private/var/file", "com.hakios.second", 512 * 1024 },
		{ "/private/var/file", "com.hakios.empty", 0 },
		{ "/private/var/dir", "com.hakios.directory", 10 },
		{ "/private/var/link", "com.hakios.link", 12 },
	};
	for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); i++) {
		if (restoring) {
			require(getxattr(fixtures[i].path, fixtures[i].name, actual, sizeof(actual), 0, XATTR_NOFOLLOW)
			    == (ssize_t)fixtures[i].bytes && memcmp(actual, expected, fixtures[i].bytes) == 0, fixtures[i].name);
		} else {
			require(setxattr(fixtures[i].path, fixtures[i].name, expected, fixtures[i].bytes, 0, XATTR_NOFOLLOW)
			    == 0, fixtures[i].name);
		}
	}
	for (unsigned i = 0; i < 160; i++) {
		memset(name, 'a', sizeof(name) - 1);
		memcpy(name, "com.hakios.", 11);
		name[11] = '0' + i / 100;
		name[12] = '0' + i / 10 % 10;
		name[13] = '0' + i % 10;
		name[sizeof(name) - 1] = 0;
		if (restoring) {
			require(getxattr("/private/var/file", name, actual, sizeof(actual), 0, XATTR_NOFOLLOW)
			    == 1 && actual[0] == (uint8_t)i, "long attribute names");
		} else {
			uint8_t value = (uint8_t)i;
			require(setxattr("/private/var/file", name, &value, sizeof(value), 0, XATTR_NOFOLLOW)
			    == 0, "long attribute names");
		}
	}
	if (restoring) {
		require(listxattr("/private/var/file", NULL, 0, XATTR_NOFOLLOW) > 16384, "restored name-list length");
	}
}

int
main(int argc, char **argv, char **envp)
{
	char data[5], target[5];
	int console = open("/dev/console", O_RDWR, 0);

	(void)argc;
	(void)argv;
	(void)envp;
	require(console >= 0, "console");
	require(dup2(console, 1) >= 0 && dup2(console, 2) >= 0, "log stdio");
	printf("var_store_test: starting xattr round trip\n");
	require(mount("ramfs", "/private/var", 0, NULL) == 0, "mount data ramfs");
	require(mount("ramfs", "/archive", 0, NULL) == 0, "mount archive ramfs");
	int fd = open("/private/var/file", O_CREAT | O_RDWR, 0640);
	require(fd >= 0 && write(fd, "data", 4) == 4 && close(fd) == 0, "create file");
	require(mkdir("/private/var/dir", 0750) == 0, "mkdir");
	require(symlink("file", "/private/var/link") == 0, "symlink");
	for (size_t i = 0; i < sizeof(expected); i++) {
		expected[i] = (uint8_t)(i * 31 + (i >> 8));
	}
	attrs(0);
	store("save", 0);
	require(mini_syscall(159, (long)"/private/var", 0, 0, 0, 0, 0) == 0, "unmount source ramfs");
	store("load", 1);
	require(mount("ramfs", "/private/var", 0, NULL) == 0, "mount fresh ramfs");
	store("load", 0);
	attrs(1);
	fd = open("/private/var/file", O_RDONLY, 0);
	require(fd >= 0 && read(fd, data, sizeof(data)) == 4 && memcmp(data, "data", 4) == 0,
	    "restored file body");
	close(fd);
	require(readlink("/private/var/link", target, sizeof(target)) == 4 &&
	    memcmp(target, "file", 4) == 0, "restored link target");
	printf("var_store_test: xattr round trip and failure reporting passed\n");
	for (;;) {
		usleep(1000000);
	}
}

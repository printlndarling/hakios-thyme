/* QEMU process 1 for the RAMFS archive round trip. */
#include "mini.h"

/* Exercise the production slot writer against sparse RAMFS files. */
#define main var_store_command
#include "var_store.c"
#undef main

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

static int
run_store(const char *mode, const char *destination, uint64_t limit)
{
	int status = 0;
	pid_t pid = fork();

	require(pid >= 0, "fork var_store");
	if (pid == 0) {
		if (limit != 0) {
			struct { uint64_t current, maximum; } rlimit = { limit, limit };

			/* Darwin setrlimit(RLIMIT_FSIZE, ...). */
			if (mini_syscall(195, 1, (long)&rlimit, 0, 0, 0, 0) != 0) {
				_exit(125);
			}
		}
		char *args[] = { "var_store", (char *)mode, (char *)destination, NULL };

		execve("/sbin/var_store", args, environ);
		_exit(127);
	}
	require(wait4(pid, &status, 0, NULL) == pid, "wait var_store");
	return status;
}

static void
store(const char *mode, const char *destination, int expected_status)
{
	int status = run_store(mode, destination, 0);

	require(WIFEXITED(status) && WEXITSTATUS(status) == expected_status, mode);
}

static void
source_body(const char *expected, int replace)
{
	char bytes[5];
	int fd = open("/private/var/file", replace ? O_WRONLY : O_RDONLY, 0);

	require(fd >= 0, "open data file");
	if (replace) {
		require(write(fd, expected, 4) == 4, "update source data");
	} else {
		require(read(fd, bytes, sizeof(bytes)) == 4 && memcmp(bytes, expected, 4) == 0,
		    "restored file body");
	}
	close(fd);
}

static void
unmount_data(void)
{
	require(mini_syscall(159, (long)"/private/var", 0, 0, 0, 0, 0) == 0, "unmount source ramfs");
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

static struct head
expect_slot(int slot, uint64_t generation)
{
	struct head h;

	require(read_head(slot, &h) && h.generation == generation && pass(&h, 0),
	    "expected valid archive generation");
	return h;
}

static void
damage_slot(int slot, uint64_t generation)
{
	struct head h = expect_slot(slot, generation);
	off_t offset = slot_at(slot) + BLOCK + (off_t)h.bytes - 1;
	uint8_t byte;

	require(pread(fd, &byte, 1, offset) == 1, "read last archive byte");
	byte ^= 0x80;
	require(pwrite(fd, &byte, 1, offset) == 1 &&
	    read_head(slot, &h) && h.generation == generation && !pass(&h, 0),
	    "damage body while preserving its valid header");
}

static void
two_slot_recovery(void)
{
	uint64_t limit = (uint64_t)slot_at(0) + BLOCK;
	int status;

	crc_init();
	fd = open("/archive/two-slot.store", O_CREAT | O_EXCL | O_RDWR, 0600);
	require(fd >= 0 && ftruncate(fd, slot_at(SLOTS - 1) + SLOT_BYTES) == 0, "create sparse two-slot store");
	buffer = mmap(NULL, BUFFER, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	already = mmap(NULL, BUFFER, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	links = mmap(NULL, LINKS * sizeof(*links), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	require(buffer != MAP_FAILED && already != MAP_FAILED && links != MAP_FAILED, "archive buffers");

	require(save() && save(), "write two generations");
	damage_slot(1, 2);
	require(save(), "replace corrupt newest slot");
	expect_slot(0, 1);
	expect_slot(1, 3);
	require(save(), "write next generation in the other slot");
	damage_slot(0, 4);

	pid_t child = fork();
	require(child >= 0, "fork interrupted slot writer");
	if (child == 0) {
		struct { uint64_t current, maximum; } rlimit = { limit, limit };

		if (mini_syscall(195, 1, (long)&rlimit, 0, 0, 0, 0) != 0) {
			_exit(125);
		}
		_exit(save() ? 0 : 1);
	}
	require(wait4(child, &status, 0, NULL) == child &&
	    (WTERMSIG(status) == 25 || (WIFEXITED(status) && WEXITSTATUS(status) == 1)), "interrupt slot save");
	struct head absent;
	require(!read_head(0, &absent), "interrupted save left the overwritten header uncommitted");
	expect_slot(1, 3);
	require(save() && save(), "retry and advance both slots");
	expect_slot(0, 4);
	struct head newest = expect_slot(1, 5);

	require(ftruncate(fd, slot_at(1) + BLOCK + BLOCK) == 0, "simulate unreadable slot body");
	require(!save() && archive_read_error, "read error refuses save");
	expect_slot(0, 4);
	require(read_head(1, &absent) && memcmp(&absent, &newest, sizeof(newest)) == 0,
	    "I/O failure preserves the newest header");
	close(fd);
	fd = -1;
	printf("var_store_test: preserved the last valid slot through corruption, interruption and a read error\n");
}

int
main(int argc, char **argv, char **envp)
{
	char target[5];
	struct stat original, got;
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
	store("save", archive, 0);
	require(chmod(archive, 0640) == 0 && chown(archive, 501, 20) == 0 && stat(archive, &original) == 0,
	    "prepare existing archive");
	require(original.st_size > 65536, "archive larger than failure limit");

	const char inside[] = "/private/var/archive.store";
	store("save", inside, 0);
	store("save", inside, 0);
	require(stat(inside, &got) == 0 && got.st_size == original.st_size && unlink(inside) == 0,
	    "archive excludes its own staging and destination files");

	source_body("next", 1);
	int status = run_store("save", archive, 65536);
	printf("var_store_test: capped save wait status %d\n", status);
	require(WTERMSIG(status) == 25 || (WIFEXITED(status) && WEXITSTATUS(status) == 1),
	    "save interrupted by file size limit");
	require(stat(archive, &got) == 0 && got.st_ino == original.st_ino && got.st_size == original.st_size,
	    "old archive survives interrupted save");
	unmount_data();
	store("load", archive, 1);
	require(mount("ramfs", "/private/var", 0, NULL) == 0, "mount fresh ramfs");
	store("load", archive, 0);
	source_body("data", 0);
	printf("var_store_test: interrupted save preserved the previous archive\n");

	source_body("next", 1);
	const char archive_link[] = "/archive/latest.store";
	require(symlink("data.store", archive_link) == 0, "create archive symlink");
	store("save", archive_link, 0);
	require(lstat(archive_link, &got) == 0 && (got.st_mode & S_IFMT) == S_IFLNK,
	    "save through symlink preserves the link");
	require(stat(archive, &got) == 0 && got.st_ino != original.st_ino &&
	    got.st_uid == 501 && got.st_gid == 20 && (got.st_mode & 0777) == 0640, "atomic replacement and archive permissions");
	unmount_data();
	require(mount("ramfs", "/private/var", 0, NULL) == 0, "mount fresh ramfs for replacement");
	store("load", archive, 0);
	source_body("next", 0);
	attrs(1);
	require(readlink("/private/var/link", target, sizeof(target)) == 4 &&
	    memcmp(target, "file", 4) == 0, "restored link target");
	two_slot_recovery();
	printf("var_store_test: xattr round trip and failure reporting passed\n");
	for (;;) {
		usleep(1000000);
	}
}

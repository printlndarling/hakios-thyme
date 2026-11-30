/*
 * hfs_test: HFS Plus, built into the kernel (bsd/hfs), on a disk of its own -- what the data volume on the phone's flash
 * will be asked to do, tried first in QEMU on a virtio disk.
 *
 * A static program with no libc, run as process 1 from a tiny APFS root that has /dev, /mnt and this as
 * /sbin/launchd (qemu/run-hfs-test.sh). It mounts the volume, reads its size, writes a megabyte, reads it back,
 * renames, counts its own boots in a file on the volume, unmounts, mounts again and checks everything is still
 * there. HFS_TEST_PERSISTENCE mounts /private/var and checks the previous boot.
 * It leaves writes buffered for the timer or uses F_FULLFSYNC before a hard stop.
 */
#include <fcntl.h>
#include <sys/stat.h>

typedef unsigned long u64;
typedef unsigned int u32;
typedef unsigned short u16;

static long
sys6(long num, long a, long b, long c, long d, long e, long f)
{
	register long x16 __asm__("x16") = num;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	register long x5 __asm__("x5") = f;
	long carry;
	__asm__ volatile ("svc #0x80\n cset %1, cs" : "+r" (x0), "=r" (carry) : "r" (x16), "r" (x1), "r" (x2), "r" (x3),
	    "r" (x4), "r" (x5) : "memory", "cc");
	return carry ? -x0 : x0;
}
#define sys3(n, a, b, c) sys6(n, (long)(a), (long)(b), (long)(c), 0, 0, 0)

enum { SYS_exit = 1, SYS_read = 3, SYS_write = 4, SYS_open = 5, SYS_close = 6, SYS_unlink = 10,
       SYS_fcntl = 92, SYS_select = 93, SYS_fsync = 95,
       SYS_fchown = 123, SYS_fchmod = 124, SYS_rename = 128, SYS_mkdir = 136, SYS_unmount = 159, SYS_mount = 167,
       SYS_fgetxattr = 235, SYS_fsetxattr = 237, SYS_fstat64 = 339, SYS_statfs64 = 345 };

#ifndef HFS_TEST_PERSISTENCE
#define HFS_TEST_PERSISTENCE 0
#endif
#ifndef HFS_TEST_CRASH_AFTER_SYNC
#define HFS_TEST_CRASH_AFTER_SYNC 0
#endif
#ifndef HFS_TEST_EXPECT_BOOT
#define HFS_TEST_EXPECT_BOOT 0
#endif
#ifndef HFS_TEST_SQLITE
#define HFS_TEST_SQLITE 0
#endif
#if HFS_TEST_PERSISTENCE
#define HFS_MOUNTPOINT "/private/var"
#else
#define HFS_MOUNTPOINT "/mnt"
#endif

static unsigned long
slen(const char *s)
{
	unsigned long n = 0;
	while (s[n]) {
		n++;
	}
	return n;
}

static long console = -1;

static void
say(const char *s)
{
	sys3(SYS_write, console, s, slen(s));
}

static void
num(long v)
{
	char b[24];
	int i = 23;
	int neg = v < 0;
	b[i] = 0;
	if (neg) {
		v = -v;
	}
	do {
		b[--i] = '0' + v % 10;
		v /= 10;
	} while (v);
	if (neg) {
		b[--i] = '-';
	}
	say(b + i);
}

static void
fail(const char *what, long err)
{
	say("hfs_test: FAILED: ");
	say(what);
	say(" (");
	num(err);
	say(")\n");
	sys3(SYS_exit, 1, 0, 0);
}

/* struct hfs_mount_args as user space passes it (bsd/hfs/hfs_mount.h) */
struct hfs_args {
	const char *fspec;
	u32 uid, gid;
	u16 mask, pad;
	u32 encoding;
	int tz[2];
	int flags, journal_tbuffer_size, journal_flags, journal_disable;
};

static char buf[1 << 20], back[1 << 20];

static long
mount_hfs(void)
{
	struct hfs_args a = { .fspec = "/dev/rvblk0" };
	return sys6(SYS_mount, (long)"hfs", (long)HFS_MOUNTPOINT, 0, (long)&a, 0, 0);
}

static void
fill(char *p, u32 seed)
{
	for (u32 i = 0; i < sizeof(buf); i++) {
		seed = seed * 1103515245 + 12345;
		p[i] = (char)(seed >> 16);
	}
}

static int
same(const char *a, const char *b, unsigned long n)
{
	for (unsigned long i = 0; i < n; i++) {
		if (a[i] != b[i]) {
			return 0;
		}
	}
	return 1;
}

static long
read_all(const char *path, char *into, unsigned long n)
{
	long fd = sys3(SYS_open, path, O_RDONLY, 0), got = 0, r = 0;
	if (fd < 0) {
		return fd;
	}
	while (got < (long)n && (r = sys3(SYS_read, fd, into + got, n - got)) > 0) {
		got += r;
	}
	sys3(SYS_close, fd, 0, 0);
	return r < 0 ? r : got;
}

static const char test_xattr[] = "com.hakios.persistence-test";

static void
set_metadata(long fd, long boot)
{
	long r;

	if ((r = sys3(SYS_fchown, fd, 501, 20)) < 0) {
		fail("set uid/gid", r);
	}
	if ((r = sys3(SYS_fchmod, fd, 0640, 0)) < 0) {
		fail("set permissions", r);
	}
	if ((r = sys6(SYS_fsetxattr, fd, (long)test_xattr, (long)&boot, sizeof(boot), 0, 0)) < 0) {
		fail("set xattr", r);
	}
}

static void
check_metadata(const char *path, long boot)
{
	struct stat st;
	long value, r;
	long fd = sys3(SYS_open, path, O_RDONLY, 0);

	if (fd < 0) {
		fail("open previous file for metadata", fd);
	}
	if ((r = sys3(SYS_fstat64, fd, &st, 0)) < 0) {
		fail("stat previous file", r);
	}
	if (st.st_uid != 501 || st.st_gid != 20 || (st.st_mode & 07777) != 0640) {
		fail("previous file permissions or uid/gid differ", st.st_mode);
	}
	r = sys6(SYS_fgetxattr, fd, (long)test_xattr, (long)&value, sizeof(value), 0, 0);
	if (r != sizeof(value) || value != boot) {
		fail("previous file xattr differs", r);
	}
	sys3(SYS_close, fd, 0, 0);
	say("hfs_test: previous boot permissions, owner and xattr matched\n");
}

static void
full_fsync(long fd, const char *what)
{
	long r = sys3(SYS_fcntl, fd, F_FULLFSYNC, 0);

	if (r < 0) {
		fail(what, r);
	}
}

static void
sqlite_fixture(const char *source, const char *target, int verify)
{
	long count = read_all(source, buf, sizeof(buf)), r;

	if (count <= 0 || count >= (long)sizeof(buf)) {
		fail("read SQLite fixture", count);
	}
	if (verify) {
		r = read_all(target, back, sizeof(back));
		if (r != count || !same(buf, back, count)) {
			fail("recovered SQLite file differs", r);
		}
		return;
	}
	long fd = sys3(SYS_open, target, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) {
		fail("create SQLite file", fd);
	}
	if ((r = sys3(SYS_write, fd, buf, count)) != count) {
		fail("write SQLite file", r);
	}
	if (HFS_TEST_CRASH_AFTER_SYNC) {
		full_fsync(fd, "F_FULLFSYNC SQLite file");
	}
	/* Keep the file open until the timer or the hard stop. */
}

static void
sqlite_files(int verify)
{
	sqlite_fixture("/fixture/session.sqlite", HFS_MOUNTPOINT "/d/session.sqlite", verify);
	sqlite_fixture("/fixture/session.sqlite-wal", HFS_MOUNTPOINT "/d/session.sqlite-wal", verify);
	if (verify) {
		say("hfs_test: previous boot SQLite database and WAL matched\n");
	}
}

void
_start(void)
{
	long r, fd;
	unsigned char sfs[2168];

	console = sys3(SYS_open, "/dev/console", O_RDWR, 0);
	say("hfs_test: start\n");
	if ((r = mount_hfs()) < 0) {
		fail("mount hfs /dev/rvblk0 on " HFS_MOUNTPOINT, r);
	}
	say("hfs_test: mounted\n");

	if ((r = sys3(SYS_statfs64, HFS_MOUNTPOINT, sfs, 0)) < 0) {
		fail("statfs " HFS_MOUNTPOINT, r);
	}
	u32 bsize = *(u32 *)(sfs + 0);
	u64 blocks = *(u64 *)(sfs + 8), bfree = *(u64 *)(sfs + 16);
	say("hfs_test: statfs: type ");
	say((const char *)(sfs + 72));
	say(", ");
	num((long)(blocks * bsize >> 20));
	say(" MB, free ");
	num((long)(bfree * bsize >> 20));
	say(" MB\n");

	/* the boots this volume has seen: a counter in a file on it */
	long counter[2] = { 0 };
	r = read_all(HFS_MOUNTPOINT "/boots", (char *)counter, sizeof(counter[0]) + 1);
	long boots = r == -2 ? 0 : counter[0]; /* ENOENT: a fresh volume */
	if (r != -2 && (r != sizeof(counter[0]) || boots <= 0)) {
		fail("read previous boot counter", r);
	}
	if (HFS_TEST_EXPECT_BOOT && boots != HFS_TEST_EXPECT_BOOT - 1) {
		fail("unexpected previous boot number", boots);
	}
	if (HFS_TEST_PERSISTENCE && boots > 0) {
		fill(buf, (u32)boots);
		r = read_all(HFS_MOUNTPOINT "/d/g", back, sizeof(back));
		if (r != (long)sizeof(back) || !same(buf, back, sizeof(buf))) {
			fail("read previous boot after loader return", r);
		}
		say("hfs_test: previous boot data matched\n");
		if (HFS_TEST_EXPECT_BOOT > 1) {
			check_metadata(HFS_MOUNTPOINT "/d/g", boots);
		}
		if (HFS_TEST_SQLITE) {
			sqlite_files(1);
		}
	}
	boots++;
	if ((fd = sys3(SYS_open, HFS_MOUNTPOINT "/boots", O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0 ||
	    sys3(SYS_write, fd, &boots, sizeof(boots)) != sizeof(boots) ||
	    (!HFS_TEST_PERSISTENCE && sys3(SYS_fsync, fd, 0, 0) < 0)) {
		fail("write boot counter", fd);
	}
	long boot_fd = fd;
	if (!HFS_TEST_PERSISTENCE) {
		sys3(SYS_close, fd, 0, 0);
	}
	say("hfs_test: this volume's boot number ");
	num(boots);
	say("\n");

	sys3(SYS_mkdir, HFS_MOUNTPOINT "/d", 0755, 0);
	fill(buf, (u32)boots);
	const char *file = HFS_TEST_PERSISTENCE ? HFS_MOUNTPOINT "/d/g" : HFS_MOUNTPOINT "/d/f";
	if ((fd = sys3(SYS_open, file, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0) {
		fail("create test file", fd);
	}
	if ((r = sys3(SYS_write, fd, buf, sizeof(buf))) != (long)sizeof(buf)) {
		fail("write 1 MB", r);
	}
	if (HFS_TEST_PERSISTENCE) {
		set_metadata(fd, boots);
		if (HFS_TEST_SQLITE) {
			sqlite_files(0);
		}
		if (HFS_TEST_CRASH_AFTER_SYNC) {
			full_fsync(fd, "F_FULLFSYNC data file");
			full_fsync(boot_fd, "F_FULLFSYNC boot counter");
			say("hfs_test: F_FULLFSYNC completed; waiting for hard stop\n");
		} else {
			say("hfs_test: buffered writes complete; waiting for loader return\n");
		}
		for (;;) {
			struct { long sec; int usec; } timeout = { 1, 0 };
			sys6(SYS_select, 0, 0, 0, 0, (long)&timeout, 0);
		}
	}
	if ((r = sys3(SYS_fsync, fd, 0, 0)) < 0) {
		fail("fsync", r);
	}
	sys3(SYS_close, fd, 0, 0);
	if ((r = read_all(HFS_MOUNTPOINT "/d/f", back, sizeof(back))) != (long)sizeof(back) || !same(buf, back, sizeof(buf))) {
		fail("read the megabyte back", r);
	}
	say("hfs_test: 1 MB written and read back the same\n");
	sys3(SYS_unlink, HFS_MOUNTPOINT "/d/g", 0, 0);
	if ((r = sys3(SYS_rename, HFS_MOUNTPOINT "/d/f", HFS_MOUNTPOINT "/d/g", 0)) < 0) {
		fail("rename", r);
	}

	if ((r = sys3(SYS_unmount, HFS_MOUNTPOINT, 0, 0)) < 0) {
		fail("unmount", r);
	}
	if ((r = mount_hfs()) < 0) {
		fail("mount again", r);
	}
	for (unsigned long i = 0; i < sizeof(back); i++) {
		back[i] = 0;
	}
	if ((r = read_all(HFS_MOUNTPOINT "/d/g", back, sizeof(back))) != (long)sizeof(back) || !same(buf, back, sizeof(buf))) {
		fail("the megabyte after unmount and mount", r);
	}
	if ((r = sys3(SYS_unmount, HFS_MOUNTPOINT, 0, 0)) < 0) {
		fail("unmount again", r);
	}
	say("hfs_test: after unmount and mount, the same; boots counted ");
	num(boots);
	say("\nhfs_test: ALL OK\n");
	sys3(SYS_exit, 0, 0, 0);
}

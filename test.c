/* Tests for binaryfs.h.
 *
 * Build and run from this directory:
 *   cc -std=gnu11 -Wall -Wextra -Wpedantic -Werror -I. test.c -o test && ./test
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- fault injection ----
 * binaryfs.h retries syscalls that fail with EINTR and reports hard failures
 * through errno. Capture the real functions first, then remap the ones the
 * header calls, so one injected EINTR proves a retry and one injected error
 * proves the failure path. Headers needed by the remapped names are included
 * above, before the macros exist. */
static int (*const real_open)(const char *, int, ...) = open;
static ssize_t (*const real_write)(int, const void *, size_t) = write;
static ssize_t (*const real_read)(int, void *, size_t) = read;
static int (*const real_link)(const char *, const char *) = link;
static int (*const real_flock)(int, int) = flock;
static int (*const real_fstat)(int, struct stat *) = fstat;
static void *(*const real_mmap)(void *, size_t, int, int, int, off_t) = mmap;
static int (*const real_fchmod)(int, mode_t) = fchmod;
static int (*const real_unlink)(const char *) = unlink;
static int (*const real_lstat)(const char *, struct stat *) = lstat;
static int (*const real_fcntl)(int, int, ...) = fcntl;
static int (*const real_mkstemp)(char *) = mkstemp;
static int (*const real_fsync)(int) = fsync;

static int open_eintr_left;
static int open_fail_readonly_left;
static int open_fail_errno;
static int write_eintr_left;
static int write_short_left;
static int write_fail_left;
static int write_fail_errno;
static int read_eintr_left;
static int read_short_left;
static int read_fail_left;
static int read_fail_errno;
static int link_race_left;
static int link_eintr_left;
static int link_fail_left;
static int link_fail_errno;
static int flock_eintr_left;
static int flock_fail_left;
static int flock_fail_errno;
static int fstat_eintr_left;
static int fstat_fail_left;
static int fstat_fail_errno;
/* Let the next N fstat calls succeed before the failure is injected, so a
 * specific call site (the stale-recovery verification) can be targeted. */
static int fstat_fail_skip;
static int mmap_eintr_left;
static int mmap_fail_left;
static int mmap_fail_errno;
static int mmap_last_fd = -1;
static int fchmod_eintr_left;
static int fchmod_fail_left;
static int fchmod_fail_errno;
static int unlink_eintr_left;
static int unlink_fail_left;
static int unlink_fail_errno;
static int lstat_eintr_left;
static int lstat_fail_left;
static int lstat_fail_errno;
/* Counts lstat calls made by the header (the shim is only reachable from
 * included code): proves the common path stats nothing and the stale path
 * spends exactly one lstat. */
static int lstat_calls;
static int fcntl_fail_left;
static int fcntl_fail_errno;
static int mkstemp_eintr_left;
static int mkstemp_fail_left;
static int mkstemp_fail_errno;
static int fsync_eintr_left;
static int fsync_fail_left;
static int fsync_fail_errno;
static char last_tmp_name[512];
/* Simulate a concurrent process replacing the counter path while a stale file
 * is being verified (N2): the next read of that file swaps it for user data. */
static char replace_path[512];
static int replace_left;
static int replace_mode; /* 0: replace with payload, 1: remove the path */
static const char replace_payload[] = "user data that must survive\n";

static int test_link(const char *, const char *);
static int test_flock(int, int);
static int test_fstat(int, struct stat *);
static void *test_mmap(void *, size_t, int, int, int, off_t);
static int test_fchmod(int, mode_t);
static int test_unlink(const char *);
static int test_lstat(const char *, struct stat *);
static int test_fcntl(int, int, ...);
static int test_mkstemp(char *);
static int test_fsync(int);
static ssize_t test_read(int, void *, size_t);

static int
test_open(const char *path, int flags, ...)
{
	va_list ap;
	va_start(ap, flags);
	mode_t mode = (flags & O_CREAT) ? va_arg(ap, mode_t) : 0;
	va_end(ap);
	if (open_eintr_left > 0) {
		--open_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (open_fail_readonly_left > 0 && (flags & O_ACCMODE) == O_RDONLY) {
		--open_fail_readonly_left;
		errno = open_fail_errno;
		return -1;
	}
	return real_open(path, flags, mode);
}

static ssize_t
test_write(int fd, const void *buf, size_t len)
{
	if (write_eintr_left > 0) {
		--write_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (write_fail_left > 0) {
		--write_fail_left;
		errno = write_fail_errno;
		return -1;
	}
	if (write_short_left > 0 && len > 0) {
		--write_short_left;
		return (ssize_t)(len - 1);
	}
	return real_write(fd, buf, len);
}

static ssize_t
test_read(int fd, void *buf, size_t len)
{
	if (read_eintr_left > 0) {
		--read_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (read_fail_left > 0) {
		--read_fail_left;
		errno = read_fail_errno;
		return -1;
	}
	ssize_t n = real_read(fd, buf, len);
	if (read_short_left > 0 && n > 0) {
		--read_short_left;
		return n - 1;
	}
	/* The stale check has read the old inode; replace the path now so the
	 * removal step no longer sees the file it validated. */
	if (replace_left > 0 && replace_path[0]) {
		--replace_left;
		(void)real_unlink(replace_path);
		if (replace_mode == 0) {
			int rfd = real_open(replace_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
			if (rfd >= 0) {
				(void)real_write(rfd, replace_payload, sizeof replace_payload - 1);
				close(rfd);
			}
		}
	}
	return n;
}

static int
test_flock(int fd, int operation)
{
	if (flock_eintr_left > 0) {
		--flock_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (flock_fail_left > 0) {
		--flock_fail_left;
		errno = flock_fail_errno;
		return -1;
	}
	return real_flock(fd, operation);
}

static int
test_fstat(int fd, struct stat *st)
{
	if (fstat_eintr_left > 0) {
		--fstat_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (fstat_fail_left > 0 && fstat_fail_skip == 0) {
		--fstat_fail_left;
		errno = fstat_fail_errno;
		return -1;
	}
	if (fstat_fail_skip > 0)
		--fstat_fail_skip;
	return real_fstat(fd, st);
}

static void *
test_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
	mmap_last_fd = fd;
	if (mmap_eintr_left > 0) {
		--mmap_eintr_left;
		errno = EINTR;
		return MAP_FAILED;
	}
	if (mmap_fail_left > 0) {
		--mmap_fail_left;
		errno = mmap_fail_errno;
		return MAP_FAILED;
	}
	return real_mmap(addr, len, prot, flags, fd, off);
}

static int
test_fchmod(int fd, mode_t mode)
{
	if (fchmod_eintr_left > 0) {
		--fchmod_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (fchmod_fail_left > 0) {
		--fchmod_fail_left;
		errno = fchmod_fail_errno;
		return -1;
	}
	return real_fchmod(fd, mode);
}

static int
test_unlink(const char *path)
{
	if (unlink_eintr_left > 0) {
		--unlink_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (unlink_fail_left > 0) {
		--unlink_fail_left;
		errno = unlink_fail_errno;
		return -1;
	}
	return real_unlink(path);
}

static int
test_lstat(const char *path, struct stat *st)
{
	++lstat_calls;
	if (lstat_eintr_left > 0) {
		--lstat_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (lstat_fail_left > 0) {
		--lstat_fail_left;
		errno = lstat_fail_errno;
		return -1;
	}
	return real_lstat(path, st);
}

/* True for the fcntl commands that take an int argument. Reading a variadic
 * argument a caller never passed is undefined behaviour, so F_GETFD and the
 * other no-argument commands must not go through va_arg. */
static bool
fcntl_takes_int_arg(int cmd)
{
	switch (cmd) {
	case F_DUPFD:
	case F_DUPFD_CLOEXEC:
	case F_SETFD:
	case F_SETFL:
	case F_SETOWN:
		return true;
	default:
		return false;
	}
}

static int
test_fcntl(int fd, int cmd, ...)
{
	int arg = 0;
	bool has_arg = fcntl_takes_int_arg(cmd);
	if (has_arg) {
		va_list ap;
		va_start(ap, cmd);
		arg = va_arg(ap, int);
		va_end(ap);
	}
	if (fcntl_fail_left > 0) {
		--fcntl_fail_left;
		errno = fcntl_fail_errno;
		return -1;
	}
	return has_arg ? real_fcntl(fd, cmd, arg) : real_fcntl(fd, cmd);
}

static int
test_mkstemp(char *tmpl)
{
	if (mkstemp_eintr_left > 0) {
		--mkstemp_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (mkstemp_fail_left > 0) {
		--mkstemp_fail_left;
		errno = mkstemp_fail_errno;
		return -1;
	}
	int fd = real_mkstemp(tmpl);
	if (fd >= 0)
		snprintf(last_tmp_name, sizeof last_tmp_name, "%s", tmpl);
	return fd;
}

static int
test_fsync(int fd)
{
	if (fsync_eintr_left > 0) {
		--fsync_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (fsync_fail_left > 0) {
		--fsync_fail_left;
		errno = fsync_fail_errno;
		return -1;
	}
	return real_fsync(fd);
}

#define open    test_open
#define write   test_write
#define read    test_read
#define link    test_link
#define flock   test_flock
#define fstat   test_fstat
#define mmap    test_mmap
#define fchmod  test_fchmod
#define unlink  test_unlink
#define lstat   test_lstat
#define fcntl   test_fcntl
#define mkstemp test_mkstemp
#define fsync   test_fsync
#include "binaryfs.h"
#undef open
#undef write
#undef read
#undef link
#undef flock
#undef fstat
#undef mmap
#undef fchmod
#undef unlink
#undef lstat
#undef fcntl
#undef mkstemp
#undef fsync

static int failures;

#define CHECK(cond, msg)                                                      \
	do {                                                                  \
		if (cond) {                                                   \
			printf("ok:   %s\n", msg);                            \
		} else {                                                      \
			printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
			++failures;                                           \
		}                                                             \
	} while (0)

#define CHECK_EQ(actual, expected, msg)                                        \
	do {                                                                  \
		long long a_ = (long long)(actual);                            \
		long long e_ = (long long)(expected);                          \
		if (a_ == e_) {                                               \
			printf("ok:   %s\n", msg);                            \
		} else {                                                      \
			printf("FAIL: %s: got %lld, want %lld (%s:%d)\n", msg, \
			       a_, e_, __FILE__, __LINE__);                    \
			++failures;                                           \
		}                                                             \
	} while (0)

static int
write_text(const char *path, const char *text)
{
	int fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	ssize_t n;
	if (fd < 0)
		return -1;
	n = real_write(fd, text, strlen(text));
	close(fd);
	return n == (ssize_t)strlen(text) ? 0 : -1;
}

/* Number of open fds, or -1. The absolute value is not meaningful (the
 * directory fd and dot entries are included); a change across a loop is. */
static int
count_fds(void)
{
	DIR *d = opendir("/proc/self/fd");
	int n = 0;
	if (!d)
		return -1;
	while (readdir(d))
		++n;
	closedir(d);
	return n;
}

/* Read/write the shared word in logical (host) order: the header stores it in
 * the file byte order, so tests that poke it must convert too. */
static uint64_t
peek_word(bfs_internal_shm *m)
{
	return bfs_internal_from_file(
	    atomic_load_explicit(&m->packed, memory_order_relaxed));
}

static void
poke_word(bfs_internal_shm *m, uint64_t word)
{
	atomic_store_explicit(&m->packed, bfs_internal_to_file(word),
	                      memory_order_relaxed);
}

/* Simulate another process winning the counter-creation race: create the
 * destination first, so the header's link() fails with EEXIST once. */
static int
test_link(const char *oldpath, const char *newpath)
{
	if (link_race_left > 0) {
		--link_race_left;
		int fd = real_open(newpath, O_CREAT | O_EXCL | O_WRONLY, 0644);
		if (fd < 0)
			return -1;
		bfs_internal_shm init = {
			.magic = bfs_internal_to_file(BFS__MAGIC),
			.packed = bfs_internal_to_file(bfs_internal_pack(0, 900)),
		};
		ssize_t n = real_write(fd, &init, sizeof init);
		close(fd);
		if (n != (ssize_t)sizeof init)
			return -1;
	}
	if (link_eintr_left > 0) {
		--link_eintr_left;
		errno = EINTR;
		return -1;
	}
	if (link_fail_left > 0) {
		--link_fail_left;
		errno = link_fail_errno;
		return -1;
	}
	return real_link(oldpath, newpath);
}

int
main(void)
{
	const char *tmp_root = getenv("TMPDIR");
	if (tmp_root == NULL || tmp_root[0] == '\0')
		tmp_root = "/tmp";
	/* Half of BFS_PATH_MAX keeps every "%s/<suffix>" below in bounds and
	 * lets the compiler prove it (no -Wformat-truncation). */
	char dir[BFS_PATH_MAX / 2];
	size_t tmp_len = strlen(tmp_root);
	if (tmp_len + sizeof "/binaryfs-test-XXXXXX" > sizeof dir) {
		fprintf(stderr, "TMPDIR too long for the test scratch directory\n");
		return 1;
	}
	memcpy(dir, tmp_root, tmp_len);
	memcpy(dir + tmp_len, "/binaryfs-test-XXXXXX", sizeof "/binaryfs-test-XXXXXX");
	char path[BFS_PATH_MAX];
	char other[BFS_PATH_MAX];
	char longpath[BFS_PATH_MAX + 16];
	int64_t value = -1;
	int fd;

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(path, sizeof path, "%s/counter", dir);
	snprintf(other, sizeof other, "%s/other", dir);
	memset(longpath, 'a', sizeof longpath - 1);
	longpath[sizeof longpath - 1] = '\0';

	bfs_reader_ty reader = {0};
	bfs_writer_ty writer = {0};

	/* a. Bad arguments. */
	CHECK_EQ(bfs_reader_open(NULL, path), -EINVAL, "NULL reader handle");
	CHECK_EQ(bfs_writer_open(NULL, path), -EINVAL, "NULL writer handle");
	CHECK_EQ(bfs_reader_open(&reader, NULL), -EINVAL, "NULL path");
	CHECK_EQ(bfs_reader_open(&reader, ""), -EINVAL, "empty path");
	CHECK_EQ(bfs_reader_open(&reader, longpath), -ENAMETOOLONG, "overlong path");
	CHECK(!bfs_read_weak(&reader, &value), "read never-opened handle");
	CHECK_EQ(errno, EINVAL, "read never-opened handle errno");
	CHECK(!bfs_read_weak(NULL, &value), "read NULL handle");
	CHECK_EQ(errno, EINVAL, "read NULL handle errno");
	CHECK(!bfs_read_weak(&reader, NULL), "read NULL value");
	CHECK_EQ(errno, EINVAL, "read NULL value errno");
	CHECK_EQ(bfs_write(NULL, 1), -EINVAL, "write NULL handle");
	CHECK_EQ(bfs_write(&writer, 1), -EINVAL, "write never-opened handle");

	/* a2. Byte order: the file order is fixed (little-endian) and a host of
	 * the other order swaps around the single atomic, never inside it.
	 * BFS__FILE_SWAPS is 1 exactly when the orders differ, or when the
	 * compile-time hook forces the other order. */
	CHECK_EQ(bfs_internal_from_file(bfs_internal_to_file(UINT64_C(0x0123456789abcdef))),
	         UINT64_C(0x0123456789abcdef), "host/file conversion round-trips");
#if BFS__FILE_SWAPS
	CHECK_EQ(bfs_internal_to_file(UINT64_C(0x0123456789abcdef)),
	         __builtin_bswap64(UINT64_C(0x0123456789abcdef)),
	         "mismatched host swaps at the file boundary");
#else
	CHECK_EQ(bfs_internal_to_file(UINT64_C(0x0123456789abcdef)),
	         UINT64_C(0x0123456789abcdef), "matching host does not swap");
#endif
	/* The documented on-disk byte sequence of the V2 magic, decoded in file
	 * order, is the tag on every host. The forced hook only simulates the
	 * other host's code path, not its byte layout, so the physical bytes
	 * are only meaningful on a real host. */
#if !BFS__BYTE_ORDER_FORCED
	static const char magic_le[8] = {'A', 'M', 'T', 'C', 'T', 'R', 'I', '2'};
	uint64_t magic_word = 0;
	memcpy(&magic_word, magic_le, sizeof magic_word);
	CHECK_EQ(bfs_internal_from_file(magic_word), BFS__MAGIC_V2,
	         "magic bytes AMTCTRI2 decode in file order");
#endif

	/* b. Missing counter, then create. */
	CHECK_EQ(bfs_reader_open(&reader, path), 0, "reader open");
	CHECK(!bfs_read_weak(&reader, &value), "missing counter fails");
	CHECK_EQ(errno, ENOENT, "missing counter errno");
	CHECK_EQ(bfs_writer_open(&writer, path), 0, "writer open");
	CHECK_EQ(bfs_write(&writer, 42), 0, "writer creates counter");
	CHECK(bfs_read_weak(&reader, &value), "reader attaches");
	CHECK_EQ(value, 42, "reader sees 42");

	/* Sequence number: bumped by every write, exposed to readers. */
	uint64_t seq1 = 0;
	uint64_t seq2 = 0;
	CHECK(bfs_read_weak_seq(&reader, &value, &seq1), "reader reads seq");
	CHECK(seq1 > 0, "seq is nonzero after a write");
	CHECK_EQ(bfs_write(&writer, 43), 0, "writer writes again");
	CHECK(bfs_read_weak_seq(&reader, &value, &seq2), "reader reads second seq");
	CHECK(seq2 > seq1, "seq increases on every write");
	CHECK_EQ(value, 43, "second value visible");
	errno = 1234;
	CHECK_EQ(bfs_write(&writer, 43), 0, "writer writes with errno preset");
	CHECK_EQ(errno, 1234, "successful write preserves errno");
	CHECK(!bfs_read_weak_seq(&reader, &value, NULL), "NULL seq rejected");

	/* b2. The packed value is 32 bits: out-of-range values are rejected
	 * without touching the counter, and the boundaries round-trip. */
	uint64_t range_before = 0;
	uint64_t range_after = 0;
	CHECK(bfs_read_weak_seq(&reader, &value, &range_before), "range baseline read");
	CHECK_EQ(bfs_write(&writer, -1), -ERANGE, "negative value rejected");
	CHECK_EQ(bfs_write(&writer, (int64_t)UINT32_MAX + 1), -ERANGE,
	         "value above UINT32_MAX rejected");
	CHECK(bfs_read_weak_seq(&reader, &value, &range_after), "range read after rejects");
	CHECK_EQ(range_after, range_before, "rejected writes leave the seq alone");
	CHECK_EQ(bfs_write(&writer, 0), 0, "zero value accepted");
	CHECK_EQ(bfs_write(&writer, (int64_t)UINT32_MAX), 0, "UINT32_MAX value accepted");
	CHECK(bfs_read_weak(&reader, &value), "reader reads UINT32_MAX");
	CHECK_EQ(value, (int64_t)UINT32_MAX, "UINT32_MAX round-trips");
	CHECK_EQ(bfs_write(&writer, 43), 0, "writer restores 43");

	/* c. One writer at a time. */
	bfs_writer_ty writer2 = {0};
	CHECK_EQ(bfs_writer_open(&writer2, path), 0, "second writer handle open");
	CHECK_EQ(bfs_write(&writer2, 7), -EBUSY, "second writer is busy");
	bfs_writer_close(&writer);
	CHECK_EQ(bfs_write(&writer2, 7), 0, "second writer after first close");
	CHECK_EQ(bfs_writer_open(&writer, path), 0, "first writer reopens after close");
	bfs_writer_close(&writer2);

	/* d. Reopen without close is refused; close then reopen works. */
	bfs_writer_ty writer3 = {0};
	CHECK_EQ(bfs_writer_open(&writer3, path), 0, "writer3 open");
	CHECK_EQ(bfs_writer_open(&writer3, path), -EBUSY, "writer reopen without close");
	bfs_writer_close(&writer3);
	CHECK_EQ(bfs_writer_open(&writer3, path), 0, "writer reopen after close");
	bfs_writer_close(&writer3);
	CHECK_EQ(bfs_reader_open(&reader, path), -EBUSY, "reader reopen without close");
	bfs_reader_close(&reader);
	CHECK_EQ(bfs_reader_open(&reader, path), 0, "reader reopen after close");

	/* e. A legacy text file is recovered by the writer. */
	bfs_reader_close(&reader);
	(void)unlink(path);
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text file");
	CHECK_EQ(bfs_reader_open(&reader, path), 0, "reader open on text file");
	CHECK(!bfs_read_weak(&reader, &value), "text file is not a counter");
	CHECK_EQ(errno, EPROTO, "text file errno");
	bfs_writer_ty writer4 = {0};
	CHECK_EQ(bfs_writer_open(&writer4, path), 0, "writer open on text file");
	CHECK_EQ(bfs_write(&writer4, 55), 0, "writer recovers text file");
	bfs_writer_close(&writer4);
	CHECK(bfs_read_weak(&reader, &value), "reader attaches to recovered file");
	CHECK_EQ(value, 55, "reader sees recovered value");

	/* e2. An empty file is recovered; an arbitrary regular file is kept. */
	(void)unlink(path);
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create empty file");
	if (fd >= 0)
		close(fd);
	bfs_writer_ty writer_empty = {0};
	CHECK_EQ(bfs_writer_open(&writer_empty, path), 0, "writer open on empty file");
	CHECK_EQ(bfs_write(&writer_empty, 66), 0, "writer recovers empty file");
	bfs_writer_close(&writer_empty);
	(void)unlink(path);
	CHECK_EQ(write_text(path, "not a counter\n"), 0, "create unrelated file");
	struct stat kept;
	CHECK_EQ(stat(path, &kept), 0, "stat unrelated file");
	bfs_writer_ty writer_keep = {0};
	CHECK_EQ(bfs_writer_open(&writer_keep, path), 0, "writer open on unrelated file");
	CHECK_EQ(bfs_write(&writer_keep, 67), -EPROTO, "writer refuses unrelated file");
	bfs_writer_close(&writer_keep);
	struct stat still;
	CHECK_EQ(stat(path, &still), 0, "unrelated file still exists");
	CHECK_EQ(still.st_ino, kept.st_ino, "unrelated file keeps its inode");
	(void)unlink(path);

	/* e3. Recovery is limited to recognisable stale counters: an unrelated
	 * regular file keeps its inode, size and contents (F1). */
	(void)unlink(path);
	static const char payload[] = "irreplaceable user data, not a counter\n";
	CHECK_EQ(write_text(path, payload), 0, "create unrelated long file");
	struct stat unrelated;
	CHECK_EQ(stat(path, &unrelated), 0, "stat unrelated long file");
	bfs_writer_ty writer_unrelated = {0};
	CHECK_EQ(bfs_writer_open(&writer_unrelated, path), 0, "writer open on unrelated long file");
	CHECK_EQ(bfs_write(&writer_unrelated, 68), -EPROTO, "writer refuses unrelated long file");
	bfs_writer_close(&writer_unrelated);
	struct stat kept_unrelated;
	CHECK_EQ(stat(path, &kept_unrelated), 0, "unrelated long file still exists");
	CHECK_EQ(kept_unrelated.st_ino, unrelated.st_ino, "unrelated long file keeps its inode");
	CHECK_EQ(kept_unrelated.st_size, unrelated.st_size, "unrelated long file keeps its size");
	char back[sizeof payload] = {0};
	fd = real_open(path, O_RDONLY);
	CHECK(fd >= 0, "reopen unrelated long file");
	if (fd >= 0) {
		CHECK_EQ(read(fd, back, sizeof back - 1), (ssize_t)(sizeof payload - 1), "read unrelated long file back");
		close(fd);
	}
	CHECK_EQ(strcmp(back, payload), 0, "unrelated long file contents preserved");
	(void)unlink(path);

	/* e4. A file that replaces the counter between the stale check and the
	 * removal is preserved: recovery may remove only the inode it verified
	 * (N2). */
	(void)unlink(path);
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text for replacement race");
	snprintf(replace_path, sizeof replace_path, "%s", path);
	replace_left = 1;
	bfs_writer_ty writer_replace = {0};
	CHECK_EQ(bfs_writer_open(&writer_replace, path), 0, "replacement writer open");
	CHECK_EQ(bfs_write(&writer_replace, 1), -EPROTO, "replaced file is not recovered");
	bfs_writer_close(&writer_replace);
	CHECK_EQ(replace_left, 0, "replacement race was exercised");
	struct stat replacement;
	CHECK_EQ(stat(path, &replacement), 0, "replacement file still exists");
	CHECK_EQ(replacement.st_size, (off_t)(sizeof replace_payload - 1),
	         "replacement file keeps its size");
	char replacement_back[sizeof replace_payload] = {0};
	fd = open(path, O_RDONLY);
	CHECK(fd >= 0, "reopen replacement file");
	if (fd >= 0) {
		CHECK_EQ(read(fd, replacement_back, sizeof replacement_back - 1),
		         (ssize_t)(sizeof replace_payload - 1), "read replacement file back");
		close(fd);
	}
	CHECK_EQ(strcmp(replacement_back, replace_payload), 0,
	         "replacement file contents preserved");
	replace_path[0] = '\0';
	(void)unlink(path);

	/* f. A replaced path is noticed by the stale-path check: the reader
	 * keeps serving its old mapping for a few unchanged reads, then one
	 * lstat detects the new inode, detaches and reattaches. */
	bfs_reader_close(&reader);
	bfs_writer_ty writer5 = {0};
	CHECK_EQ(bfs_writer_open(&writer5, path), 0, "writer5 open");
	CHECK_EQ(bfs_write(&writer5, 1), 0, "writer5 publishes 1");
	CHECK_EQ(bfs_reader_open(&reader, path), 0, "reader reopens for replacement");
	CHECK(bfs_read_weak(&reader, &value), "reader reads 1");
	CHECK_EQ(value, 1, "reader value 1");
	(void)unlink(path);
	bfs_writer_ty writer6 = {0};
	CHECK_EQ(bfs_writer_open(&writer6, path), 0, "writer6 open");
	CHECK_EQ(bfs_write(&writer6, 2), 0, "writer6 recreates and publishes 2");
	int f_stats = lstat_calls;
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&reader, &value), "reader serves the stale mapping");
	CHECK_EQ(lstat_calls, f_stats, "no lstat before the stale threshold");
	CHECK(bfs_read_weak(&reader, &value), "reader reattaches after replacement");
	CHECK_EQ(value, 2, "reader sees 2");
	CHECK_EQ(lstat_calls, f_stats + 1, "replacement costs exactly one lstat");

	/* g. A path that disappears is noticed the same way. */
	(void)unlink(path);
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&reader, &value), "reader serves the unlinked mapping");
	CHECK(!bfs_read_weak(&reader, &value), "reader fails after unlink");
	CHECK_EQ(errno, ENOENT, "reader errno after unlink");
	CHECK(reader.map.m == NULL, "unlinked path detached the mapping");
	bfs_writer_close(&writer5);
	bfs_writer_close(&writer6);
	bfs_reader_close(&reader);

	/* h. Wrong magic is rejected and the file is left in place. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create corrupt file");
	if (fd >= 0) {
		char zeros[sizeof(bfs_internal_shm)] = {0};
		CHECK_EQ(real_write(fd, zeros, sizeof zeros), (ssize_t)sizeof zeros, "write corrupt file");
		close(fd);
	}
	struct stat corrupt;
	CHECK_EQ(stat(path, &corrupt), 0, "stat corrupt file");
	bfs_reader_ty reader2 = {0};
	CHECK_EQ(bfs_reader_open(&reader2, path), 0, "reader2 open");
	CHECK(!bfs_read_weak(&reader2, &value), "bad magic rejected");
	CHECK_EQ(errno, EPROTO, "bad magic errno");
	bfs_writer_ty writer7 = {0};
	CHECK_EQ(bfs_writer_open(&writer7, path), 0, "writer7 open");
	CHECK_EQ(bfs_write(&writer7, 9), -EPROTO, "writer refuses bad magic");
	bfs_writer_close(&writer7);
	struct stat kept_corrupt;
	CHECK_EQ(stat(path, &kept_corrupt), 0, "corrupt file preserved");
	CHECK_EQ(kept_corrupt.st_ino, corrupt.st_ino, "corrupt file keeps its inode");
	CHECK(!bfs_read_weak(&reader2, &value), "reader2 still rejects bad magic");
	bfs_reader_close(&reader2);
	(void)unlink(path);

	/* h2. A pre-seq 16-byte counter is rejected and left in place. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create old-layout file");
	if (fd >= 0) {
		struct {
			uint64_t magic;
			int64_t value;
		} old_layout = {BFS__MAGIC, 33};
		CHECK_EQ(real_write(fd, &old_layout, sizeof old_layout),
		         (ssize_t)sizeof old_layout, "write old-layout counter");
		close(fd);
	}
	struct stat old_counter;
	CHECK_EQ(stat(path, &old_counter), 0, "stat old-layout file");
	bfs_reader_ty reader8 = {0};
	CHECK_EQ(bfs_reader_open(&reader8, path), 0, "reader8 open");
	CHECK(!bfs_read_weak(&reader8, &value), "old layout rejected");
	CHECK_EQ(errno, EPROTO, "old layout errno");
	bfs_writer_ty writer11 = {0};
	CHECK_EQ(bfs_writer_open(&writer11, path), 0, "writer11 open");
	CHECK_EQ(bfs_write(&writer11, 77), -EPROTO, "writer refuses old layout");
	bfs_writer_close(&writer11);
	struct stat kept_old;
	CHECK_EQ(stat(path, &kept_old), 0, "old-layout file preserved");
	CHECK_EQ(kept_old.st_ino, old_counter.st_ino, "old-layout file keeps its inode");
	bfs_reader_close(&reader8);
	(void)unlink(path);

	/* h3. The magic is a native-order version tag: a foreign-endian or
	 * unknown-version counter is rejected and preserved (F9). */
	CHECK_EQ(bfs_internal_magic_version(BFS__MAGIC_V1), 1, "V1 magic is version 1");
	CHECK_EQ(bfs_internal_magic_version(BFS__MAGIC_V2), 2, "V2 magic is version 2");
	CHECK_EQ(bfs_internal_magic_version(BFS__MAGIC_CURRENT), 2, "current magic is understood");
	CHECK_EQ(bfs_internal_magic_version(0), 0, "zero magic is unknown");
	CHECK_EQ(bfs_internal_magic_version(__builtin_bswap64(BFS__MAGIC_V2)), 0,
	         "foreign-endian magic is unknown");
	static const uint64_t bad_magics[] = {
		__builtin_bswap64(BFS__MAGIC_V2), /* the tag read with the wrong endianness */
		BFS__MAGIC_V1 ^ UINT64_C(0xFF), /* an unknown future version */
	};
	for (size_t mi = 0; mi < sizeof bad_magics / sizeof bad_magics[0]; ++mi) {
		(void)unlink(path);
		fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
		CHECK(fd >= 0, "create bad-magic file");
		if (fd >= 0) {
			bfs_internal_shm bad = {
				.magic = bfs_internal_to_file(bad_magics[mi]),
				.packed = bfs_internal_to_file(bfs_internal_pack(0, 5)),
			};
			CHECK_EQ(real_write(fd, &bad, sizeof bad), (ssize_t)sizeof bad,
			         "write bad-magic counter");
			close(fd);
		}
		struct stat bad_before;
		CHECK_EQ(stat(path, &bad_before), 0, "stat bad-magic file");
		bfs_reader_ty reader_bad = {0};
		CHECK_EQ(bfs_reader_open(&reader_bad, path), 0, "bad-magic reader open");
		CHECK(!bfs_read_weak(&reader_bad, &value), "bad magic rejected");
		CHECK_EQ(errno, EPROTO, "bad magic errno");
		bfs_reader_close(&reader_bad);
		bfs_writer_ty writer_bad = {0};
		CHECK_EQ(bfs_writer_open(&writer_bad, path), 0, "bad-magic writer open");
		CHECK_EQ(bfs_write(&writer_bad, 6), -EPROTO, "writer refuses bad magic");
		bfs_writer_close(&writer_bad);
		struct stat bad_after;
		CHECK_EQ(stat(path, &bad_after), 0, "bad-magic file preserved");
		CHECK_EQ(bad_after.st_ino, bad_before.st_ino, "bad-magic file keeps its inode");
		CHECK_EQ(bad_after.st_size, bad_before.st_size, "bad-magic file keeps its size");
	}
	(void)unlink(path);

	/* h3b. A V1 seqlock counter is upgraded by the next writer (recreated as
	 * V2 under the lock); a reader rejects V1 until then because it would
	 * misread the two words as one packed word. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create V1 counter");
	if (fd >= 0) {
		bfs_internal_shm_v1 v1 = {.magic = BFS__MAGIC_V1, .value = 1234, .seq = 2};
		CHECK_EQ(real_write(fd, &v1, sizeof v1), (ssize_t)sizeof v1, "write V1 counter");
		close(fd);
	}
	bfs_reader_ty reader_v1 = {0};
	CHECK_EQ(bfs_reader_open(&reader_v1, path), 0, "V1 reader open");
	CHECK(!bfs_read_weak(&reader_v1, &value), "V1 counter is not readable before upgrade");
	CHECK_EQ(errno, EPROTO, "V1 reader errno");
	bfs_writer_ty writer_v1 = {0};
	CHECK_EQ(bfs_writer_open(&writer_v1, path), 0, "V1 writer open");
	CHECK_EQ(bfs_write(&writer_v1, 99), 0, "V1 writer upgrades and publishes");
	bfs_writer_close(&writer_v1);
	bfs_reader_close(&reader_v1);
	bfs_internal_shm upgraded = {0};
	fd = real_open(path, O_RDONLY);
	CHECK(fd >= 0, "reopen upgraded counter");
	if (fd >= 0) {
		CHECK_EQ(read(fd, &upgraded, sizeof upgraded), (ssize_t)sizeof upgraded,
		         "read upgraded counter");
		close(fd);
	}
	CHECK_EQ(bfs_internal_from_file(upgraded.magic), BFS__MAGIC_V2,
	         "upgraded counter has the V2 magic");
	CHECK_EQ(bfs_internal_pack_value(bfs_internal_from_file(upgraded.packed)), 99,
	         "upgraded counter holds the published value");
	bfs_reader_ty reader_v2 = {0};
	CHECK_EQ(bfs_reader_open(&reader_v2, path), 0, "V2 reader open");
	CHECK(bfs_read_weak(&reader_v2, &value), "V2 reader reads");
	CHECK_EQ(value, 99, "V2 reader sees the published value");
	bfs_reader_close(&reader_v2);
	(void)unlink(path);

	/* h4. The magic is stored natively: the first 8 bytes are the current
	 * version tag, which documents the on-disk encoding (F9). */
	bfs_writer_ty writer_magic = {0};
	CHECK_EQ(bfs_writer_open(&writer_magic, path), 0, "magic writer open");
	CHECK_EQ(bfs_write(&writer_magic, 7), 0, "magic writer publishes");
	bfs_writer_close(&writer_magic);
	uint64_t disk_magic = 0;
	fd = real_open(path, O_RDONLY);
	CHECK(fd >= 0, "open counter for magic read");
	if (fd >= 0) {
		CHECK_EQ(read(fd, &disk_magic, sizeof disk_magic), (ssize_t)sizeof disk_magic,
		         "read on-disk magic");
		close(fd);
	}
	CHECK_EQ(bfs_internal_from_file(disk_magic), BFS__MAGIC_CURRENT,
	         "on-disk magic is the current version tag in file order");
	(void)unlink(path);

	/* i. A directory is not a counter. */
	char subdir[BFS_PATH_MAX];
	snprintf(subdir, sizeof subdir, "%s/dir", dir);
	CHECK_EQ(mkdir(subdir, 0755), 0, "create directory");
	bfs_reader_ty reader3 = {0};
	CHECK_EQ(bfs_reader_open(&reader3, subdir), 0, "reader3 open");
	CHECK(!bfs_read_weak(&reader3, &value), "directory rejected");
	CHECK_EQ(errno, EPROTO, "directory errno");
	bfs_reader_close(&reader3);
	bfs_writer_ty writer8 = {0};
	CHECK_EQ(bfs_writer_open(&writer8, subdir), 0, "writer8 open");
	CHECK_EQ(bfs_write(&writer8, 1), -EISDIR, "writer cannot open a directory");

	/* j. A symlink is not followed. */
	bfs_writer_ty writer9 = {0};
	CHECK_EQ(bfs_writer_open(&writer9, other), 0, "writer9 open");
	CHECK_EQ(bfs_write(&writer9, 3), 0, "writer9 publishes 3");
	bfs_writer_close(&writer9);
	char linkpath[BFS_PATH_MAX];
	snprintf(linkpath, sizeof linkpath, "%s/link", dir);
	(void)unlink(linkpath);
	CHECK_EQ(symlink(other, linkpath), 0, "create symlink");
	bfs_reader_ty reader4 = {0};
	CHECK_EQ(bfs_reader_open(&reader4, linkpath), 0, "reader4 open");
	CHECK(!bfs_read_weak(&reader4, &value), "symlink rejected");
	CHECK_EQ(errno, ELOOP, "symlink errno");
	bfs_reader_close(&reader4);

	/* k. Unreadable counter (skipped as root). */
	if (geteuid() != 0) {
		CHECK_EQ(chmod(other, 0), 0, "chmod counter 000");
		bfs_reader_ty reader5 = {0};
		CHECK_EQ(bfs_reader_open(&reader5, other), 0, "reader5 open");
		CHECK(!bfs_read_weak(&reader5, &value), "unreadable counter fails");
		CHECK_EQ(errno, EACCES, "unreadable counter errno");
		bfs_reader_close(&reader5);
		CHECK_EQ(chmod(other, 0644), 0, "chmod counter back");
	} else {
		printf("skip: unreadable counter (running as root)\n");
	}

	/* l. A successful read preserves the caller's errno. */
	bfs_reader_ty reader6 = {0};
	CHECK_EQ(bfs_reader_open(&reader6, other), 0, "reader6 open");
	CHECK(bfs_read_weak(&reader6, &value), "reader6 first read");
	errno = 1234;
	CHECK(bfs_read_weak(&reader6, &value), "reader6 second read");
	CHECK_EQ(errno, 1234, "successful read preserves errno");
	bfs_reader_close(&reader6);

	/* l2. A reader keeps the fd that anchors its mapping, so the inode it
	 * maps cannot be recycled underneath it (F10). */
	bfs_reader_ty reader_anchor = {0};
	CHECK_EQ(bfs_reader_open(&reader_anchor, other), 0, "anchor reader open");
	CHECK(bfs_read_weak(&reader_anchor, &value), "anchor reader attaches");
	CHECK(reader_anchor.map.fd >= 0, "reader keeps its identity fd while mapped");
	struct stat anchor_path;
	struct stat anchor_fd;
	CHECK_EQ(lstat(other, &anchor_path), 0, "anchor lstat path");
	CHECK_EQ(fstat(reader_anchor.map.fd, &anchor_fd), 0, "anchor fstat fd");
	CHECK_EQ(anchor_fd.st_dev, anchor_path.st_dev, "anchor fd matches path dev");
	CHECK_EQ(anchor_fd.st_ino, anchor_path.st_ino, "anchor fd matches path ino");
	int anchor_fd_num = reader_anchor.map.fd;
	bfs_reader_close(&reader_anchor);
	CHECK_EQ(reader_anchor.map.fd, -1, "anchor fd cleared on close");
	CHECK_EQ(fcntl(anchor_fd_num, F_GETFD), -1, "anchor fd closed");
	CHECK_EQ(errno, EBADF, "anchor fd is EBADF after close");
	/* N3: the vararg shim reads an argument only for commands that take
	 * one; reading a missing argument is UB. A full revert of that fix
	 * removes the helper and fails to compile; a wrong classification
	 * fails here. */
	CHECK(!fcntl_takes_int_arg(F_GETFD), "F_GETFD takes no int argument");
	CHECK(!fcntl_takes_int_arg(F_GETFL), "F_GETFL takes no int argument");
	CHECK(fcntl_takes_int_arg(F_SETFD), "F_SETFD takes an int argument");

	/* l3. A recycled inode number must not keep a reader on a deleted
	 * mapping (F10). With the fd anchor the number cannot be recycled
	 * while the reader is attached; without it the reader can return the
	 * deleted counter's last value forever. */
	char reuse_path[BFS_PATH_MAX];
	snprintf(reuse_path, sizeof reuse_path, "%s/reuse", dir);
	bfs_writer_ty writer_reuse = {0};
	CHECK_EQ(bfs_writer_open(&writer_reuse, reuse_path), 0, "reuse writer open");
	CHECK_EQ(bfs_write(&writer_reuse, 1), 0, "reuse writer publishes 1");
	bfs_writer_close(&writer_reuse);
	bfs_reader_ty reader_reuse = {0};
	CHECK_EQ(bfs_reader_open(&reader_reuse, reuse_path), 0, "reuse reader open");
	CHECK(bfs_read_weak(&reader_reuse, &value), "reuse reader reads 1");
	CHECK_EQ(value, 1, "reuse reader value 1");
	struct stat reuse_stat;
	CHECK_EQ(lstat(reuse_path, &reuse_stat), 0, "stat original reuse counter");
	ino_t ino0 = reuse_stat.st_ino;
	CHECK_EQ(unlink(reuse_path), 0, "unlink original reuse counter");
	bool reused = false;
	for (int attempt = 0; attempt < 1000 && !reused; ++attempt) {
		bfs_writer_ty writer_new = {0};
		if (bfs_writer_open(&writer_new, reuse_path) != 0)
			break;
		if (bfs_write(&writer_new, 2) != 0) {
			bfs_writer_close(&writer_new);
			break;
		}
		bfs_writer_close(&writer_new);
		struct stat now;
		if (lstat(reuse_path, &now) != 0)
			break;
		reused = now.st_ino == ino0;
		if (!reused)
			(void)unlink(reuse_path);
	}
	if (!reused) {
		bfs_writer_ty writer_final = {0};
		CHECK_EQ(bfs_writer_open(&writer_final, reuse_path), 0, "reuse final writer open");
		CHECK_EQ(bfs_write(&writer_final, 2), 0, "reuse final writer publishes 2");
		bfs_writer_close(&writer_final);
	}
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&reader_reuse, &value), "reuse reader serves the deleted mapping");
	CHECK(bfs_read_weak(&reader_reuse, &value), "reuse reader rereads");
	CHECK_EQ(value, 2, "reuse reader sees the new counter, not the deleted one");
	if (!reused)
		printf("skip: inode reuse not observed; the fd anchor check above still runs\n");
	bfs_reader_close(&reader_reuse);
	(void)unlink(reuse_path);

	/* l4. A successful read preserves the caller's errno even when the attach
	 * retried an interrupted syscall (N1). */
	char errno_path[BFS_PATH_MAX];
	snprintf(errno_path, sizeof errno_path, "%s/errno", dir);
	bfs_writer_ty writer_errno = {0};
	CHECK_EQ(bfs_writer_open(&writer_errno, errno_path), 0, "errno writer open");
	CHECK_EQ(bfs_write(&writer_errno, 31), 0, "errno writer publishes 31");
	bfs_writer_close(&writer_errno);
	bfs_reader_ty reader_errno = {0};
	CHECK_EQ(bfs_reader_open(&reader_errno, errno_path), 0, "errno reader open");
	open_eintr_left = 1;
	errno = 4321;
	CHECK(bfs_read_weak(&reader_errno, &value), "read after open EINTR succeeds");
	CHECK_EQ(errno, 4321, "open EINTR retry does not clobber errno");
	CHECK_EQ(open_eintr_left, 0, "open EINTR consumed");
	bfs_reader_close(&reader_errno);
	CHECK_EQ(bfs_reader_open(&reader_errno, errno_path), 0, "errno reader reopen");
	mmap_eintr_left = 1;
	errno = 4322;
	CHECK(bfs_read_weak(&reader_errno, &value), "read after mmap EINTR succeeds");
	CHECK_EQ(errno, 4322, "mmap EINTR retry does not clobber errno");
	CHECK_EQ(mmap_eintr_left, 0, "mmap EINTR consumed");
	bfs_reader_close(&reader_errno);
	(void)unlink(errno_path);

	/* m. EINTR is retried for open and write. */
	bfs_reader_ty reader7 = {0};
	CHECK_EQ(bfs_reader_open(&reader7, other), 0, "reader7 open");
	open_eintr_left = 1;
	CHECK(bfs_read_weak(&reader7, &value), "open EINTR retried");
	CHECK_EQ(value, 3, "open EINTR read value");
	bfs_reader_close(&reader7);
	char eintr_path[BFS_PATH_MAX];
	snprintf(eintr_path, sizeof eintr_path, "%s/eintr", dir);
	write_eintr_left = 1;
	bfs_writer_ty writer10 = {0};
	CHECK_EQ(bfs_writer_open(&writer10, eintr_path), 0, "writer10 open");
	CHECK_EQ(bfs_write(&writer10, 11), 0, "write EINTR retried");
	bfs_writer_close(&writer10);

	/* n. A truncate is noticed by the stale-path check: after a few
	 * unchanged reads the reader stats before touching the mapping again,
	 * so it fails cleanly instead of faulting with SIGBUS (F2). A truncate
	 * before the threshold can still SIGBUS - documented writer contract. */
	char trunc_path[BFS_PATH_MAX];
	snprintf(trunc_path, sizeof trunc_path, "%s/trunc", dir);
	bfs_writer_ty writer_trunc = {0};
	CHECK_EQ(bfs_writer_open(&writer_trunc, trunc_path), 0, "trunc writer open");
	CHECK_EQ(bfs_write(&writer_trunc, 21), 0, "trunc writer publishes 21");
	bfs_writer_close(&writer_trunc);
	int go[2];
	int ack[2];
	CHECK_EQ(pipe(go), 0, "trunc pipe go");
	CHECK_EQ(pipe(ack), 0, "trunc pipe ack");
	pid_t pid = fork();
	CHECK(pid >= 0, "trunc fork");
	if (pid == 0) {
		char c = 'x';
		close(go[1]);
		close(ack[0]);
		bfs_reader_ty child_reader = {0};
		int64_t child_value = 0;
		if (bfs_reader_open(&child_reader, trunc_path) != 0)
			_exit(10);
		if (!bfs_read_weak(&child_reader, &child_value) || child_value != 21)
			_exit(11);
		/* Reach the stale threshold while the file is still intact, so
		 * the next read stats before loading the truncated mapping. */
		for (int i = 0; i < BFS__STALE_TICKS; ++i)
			if (!bfs_read_weak(&child_reader, &child_value))
				_exit(16);
		if (write(ack[1], &c, 1) != 1)
			_exit(12);
		if (read(go[0], &c, 1) != 1)
			_exit(13);
		errno = 0;
		if (bfs_read_weak(&child_reader, &child_value))
			_exit(14);
		if (errno != EPROTO)
			_exit(15);
		bfs_reader_close(&child_reader);
		_exit(0);
	}
	if (pid > 0) {
		char c = 'x';
		close(go[0]);
		close(ack[1]);
		if (read(ack[0], &c, 1) == 1) {
			fd = open(trunc_path, O_WRONLY);
			CHECK(fd >= 0, "trunc open for ftruncate");
			if (fd >= 0) {
				CHECK_EQ(ftruncate(fd, 0), 0, "trunc ftruncate");
				close(fd);
			}
			CHECK_EQ(write(go[1], &c, 1), 1, "trunc releases child");
		} else {
			CHECK(0, "trunc child attached");
		}
		int status = 0;
		CHECK_EQ(waitpid(pid, &status, 0), pid, "trunc waitpid");
		CHECK(WIFEXITED(status), "trunc child exits normally (no SIGBUS)");
		CHECK_EQ(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0, "trunc child sees a clean EPROTO failure");
		close(go[1]);
		close(ack[0]);
	} else {
		close(go[0]);
		close(go[1]);
		close(ack[0]);
		close(ack[1]);
	}
	(void)unlink(trunc_path);

	/* o. An empty-path write is refused with no filesystem side effects (F7). */
	char cwd[BFS_PATH_MAX];
	char scratch[BFS_PATH_MAX];
	if (getcwd(cwd, sizeof cwd)) {
		snprintf(scratch, sizeof scratch, "%s/empty-path", dir);
		CHECK_EQ(mkdir(scratch, 0755), 0, "create empty-path scratch dir");
		CHECK_EQ(chdir(scratch), 0, "chdir to empty-path scratch");
		bfs_writer_ty writer_empty = {0};
		CHECK_EQ(bfs_write(&writer_empty, 1), -EINVAL, "empty-path write rejected");
		CHECK_EQ(bfs_writer_open(&writer_empty, path), 0, "open handle before close");
		bfs_writer_close(&writer_empty);
		CHECK_EQ(bfs_write(&writer_empty, 2), -EINVAL, "closed-path write rejected");
		int entries = 0;
		DIR *scratch_dir = opendir(".");
		if (scratch_dir) {
			while (readdir(scratch_dir))
				++entries;
			closedir(scratch_dir);
		}
		CHECK_EQ(entries, 2, "no temp files created in CWD");
		CHECK_EQ(chdir(cwd), 0, "restore cwd");
		(void)rmdir(scratch);
	} else {
		CHECK(0, "getcwd for empty-path check");
	}

	/* p. A create-race write that loses the link to EEXIST still preserves
	 * the caller's errno on success (F14). */
	char race_path[BFS_PATH_MAX];
	snprintf(race_path, sizeof race_path, "%s/race", dir);
	bfs_writer_ty writer_race = {0};
	CHECK_EQ(bfs_writer_open(&writer_race, race_path), 0, "race writer open");
	link_race_left = 1;
	errno = 4242;
	CHECK_EQ(bfs_write(&writer_race, 5), 0, "create-race write succeeds");
	CHECK_EQ(errno, 4242, "create-race write preserves errno");
	CHECK_EQ(link_race_left, 0, "link race was exercised");
	bfs_writer_close(&writer_race);
	bfs_reader_ty reader_race = {0};
	int64_t race_value = 0;
	CHECK_EQ(bfs_reader_open(&reader_race, race_path), 0, "race reader open");
	CHECK(bfs_read_weak(&reader_race, &race_value), "race reader reads");
	CHECK_EQ(race_value, 5, "race writer's value is visible");
	bfs_reader_close(&reader_race);
	(void)unlink(race_path);

	/* q. Fault injection: retries and error paths in the header. */
	char inj_path[BFS_PATH_MAX];
	snprintf(inj_path, sizeof inj_path, "%s/inj", dir);
	bfs_writer_ty w_seed = {0};
	CHECK_EQ(bfs_writer_open(&w_seed, inj_path), 0, "inj seed writer open");
	CHECK_EQ(bfs_write(&w_seed, 100), 0, "inj seed writer publishes 100");
	bfs_writer_close(&w_seed);

	/* flock: EINTR is retried; a hard failure is reported. */
	bfs_writer_ty w_flock = {0};
	CHECK_EQ(bfs_writer_open(&w_flock, inj_path), 0, "flock writer open");
	flock_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_flock, 101), 0, "flock EINTR retried");
	CHECK_EQ(flock_eintr_left, 0, "flock EINTR consumed");
	bfs_writer_close(&w_flock);
	CHECK_EQ(bfs_writer_open(&w_flock, inj_path), 0, "flock writer reopen");
	flock_fail_left = 1;
	flock_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_flock, 102), -EIO, "flock hard failure reported");
	CHECK_EQ(flock_fail_left, 0, "flock failure consumed");
	bfs_writer_close(&w_flock);

	/* fstat: EINTR is retried; a hard failure is reported. */
	bfs_reader_ty r_stat = {0};
	CHECK_EQ(bfs_reader_open(&r_stat, inj_path), 0, "fstat reader open");
	fstat_eintr_left = 1;
	CHECK(bfs_read_weak(&r_stat, &value), "fstat EINTR retried");
	CHECK_EQ(value, 101, "fstat EINTR value");
	CHECK_EQ(fstat_eintr_left, 0, "fstat EINTR consumed");
	bfs_reader_close(&r_stat);
	CHECK_EQ(bfs_reader_open(&r_stat, inj_path), 0, "fstat reader reopen");
	fstat_fail_left = 1;
	fstat_fail_errno = EIO;
	errno = 0;
	CHECK(!bfs_read_weak(&r_stat, &value), "fstat failure fails read");
	CHECK_EQ(errno, EIO, "fstat failure errno");
	bfs_reader_close(&r_stat);

	/* A hard lstat failure on the stale path keeps the mapping (transient
	 * policy, F10). The check only runs after several unchanged reads. */
	CHECK_EQ(bfs_reader_open(&r_stat, inj_path), 0, "stale-path reader open");
	CHECK(bfs_read_weak(&r_stat, &value), "stale-path reader attaches");
	CHECK_EQ(value, 101, "stale-path value");
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_stat, &value), "stale-path reads repeat");
	lstat_fail_left = 1;
	lstat_fail_errno = EACCES;
	CHECK(bfs_read_weak(&r_stat, &value), "stale-path lstat failure keeps mapping");
	CHECK_EQ(value, 101, "stale-path lstat failure still reads");
	CHECK_EQ(lstat_fail_left, 0, "stale-path lstat failure consumed");
	lstat_fail_left = 0; /* contain the injection if the check above failed */
	bfs_reader_close(&r_stat);

	/* A writer's first attach goes through the same open/fstat path: an
	 * injected open EINTR is retried and a hard fstat failure is reported
	 * instead of leaving a half-attached handle. */
	bfs_writer_ty w_stat = {0};
	CHECK_EQ(bfs_writer_open(&w_stat, inj_path), 0, "writer fstat open");
	fstat_fail_left = 1;
	fstat_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_stat, 1), -EIO, "writer attach fstat failure reported");
	CHECK_EQ(fstat_fail_left, 0, "writer attach fstat failure consumed");
	CHECK(w_stat.map.m == NULL, "writer attach fstat failure leaves no mapping");
	bfs_writer_close(&w_stat);
	bfs_writer_ty w_open_eintr = {0};
	CHECK_EQ(bfs_writer_open(&w_open_eintr, inj_path), 0, "writer open-EINTR open");
	open_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_open_eintr, 101), 0, "writer attach open EINTR retried");
	CHECK_EQ(open_eintr_left, 0, "writer attach open EINTR consumed");
	bfs_writer_close(&w_open_eintr);

	/* mmap failure must close the fd it was given. */
	bfs_reader_ty r_mmap = {0};
	CHECK_EQ(bfs_reader_open(&r_mmap, inj_path), 0, "mmap reader open");
	mmap_last_fd = -1;
	mmap_fail_left = 1;
	mmap_fail_errno = ENOMEM;
	errno = 0;
	CHECK(!bfs_read_weak(&r_mmap, &value), "mmap failure fails read");
	CHECK_EQ(errno, ENOMEM, "mmap failure errno");
	CHECK(mmap_last_fd >= 0, "mmap shim saw an fd");
	CHECK_EQ(fcntl(mmap_last_fd, F_GETFD), -1, "mmap failure closes fd");
	CHECK_EQ(errno, EBADF, "mmap failure fd is closed");
	bfs_reader_close(&r_mmap);

	/* A short create write is -ENOSPC and cleans the temp file. */
	char inj_new[BFS_PATH_MAX];
	snprintf(inj_new, sizeof inj_new, "%s/inj-new", dir);
	bfs_writer_ty w_short = {0};
	CHECK_EQ(bfs_writer_open(&w_short, inj_new), 0, "short writer open");
	last_tmp_name[0] = '\0';
	write_short_left = 1;
	CHECK_EQ(bfs_write(&w_short, 1), -ENOSPC, "short create write is -ENOSPC");
	CHECK_EQ(write_short_left, 0, "short write consumed");
	CHECK(last_tmp_name[0] != '\0', "short write temp recorded");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "short write temp cleaned");

	/* A hard write failure during create is reported and the temp file is
	 * cleaned up as well. */
	char inj_writefail[BFS_PATH_MAX];
	snprintf(inj_writefail, sizeof inj_writefail, "%s/inj-writefail", dir);
	bfs_writer_ty w_writefail = {0};
	CHECK_EQ(bfs_writer_open(&w_writefail, inj_writefail), 0, "write-failure writer open");
	last_tmp_name[0] = '\0';
	write_fail_left = 1;
	write_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_writefail, 1), -EIO, "create write failure is -EIO");
	CHECK_EQ(write_fail_left, 0, "write failure consumed");
	CHECK(last_tmp_name[0] != '\0', "write failure temp recorded");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "write failure temp cleaned");
	bfs_writer_close(&w_writefail);
	CHECK_EQ(errno, ENOENT, "short write temp is gone");
	bfs_writer_close(&w_short);

	/* fchmod failure is reported and the temp file cleaned. */
	char inj_chmod[BFS_PATH_MAX];
	snprintf(inj_chmod, sizeof inj_chmod, "%s/inj-chmod", dir);
	bfs_writer_ty w_chmod = {0};
	CHECK_EQ(bfs_writer_open(&w_chmod, inj_chmod), 0, "fchmod writer open");
	last_tmp_name[0] = '\0';
	fchmod_fail_left = 1;
	fchmod_fail_errno = EPERM;
	CHECK_EQ(bfs_write(&w_chmod, 1), -EPERM, "fchmod failure reported");
	CHECK_EQ(fchmod_fail_left, 0, "fchmod failure consumed");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "fchmod temp cleaned");
	bfs_writer_close(&w_chmod);

	/* fsync: EINTR is retried; a hard failure is reported and the temp
	 * file cleaned (F6). */
	char inj_fsync[BFS_PATH_MAX];
	snprintf(inj_fsync, sizeof inj_fsync, "%s/inj-fsync", dir);
	bfs_writer_ty w_fsync = {0};
	CHECK_EQ(bfs_writer_open(&w_fsync, inj_fsync), 0, "fsync writer open");
	fsync_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_fsync, 1), 0, "fsync EINTR retried");
	CHECK_EQ(fsync_eintr_left, 0, "fsync EINTR consumed");
	bfs_writer_close(&w_fsync);
	(void)unlink(inj_fsync);

	bfs_writer_ty w_fsync_fail = {0};
	CHECK_EQ(bfs_writer_open(&w_fsync_fail, inj_fsync), 0, "fsync-fail writer open");
	last_tmp_name[0] = '\0';
	fsync_fail_left = 1;
	fsync_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_fsync_fail, 1), -EIO, "fsync failure reported");
	CHECK_EQ(fsync_fail_left, 0, "fsync failure consumed");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "fsync temp cleaned");
	bfs_writer_close(&w_fsync_fail);

	/* link failure is reported and the temp file cleaned. */
	char inj_link[BFS_PATH_MAX];
	snprintf(inj_link, sizeof inj_link, "%s/inj-link", dir);
	bfs_writer_ty w_link = {0};
	CHECK_EQ(bfs_writer_open(&w_link, inj_link), 0, "link writer open");
	last_tmp_name[0] = '\0';
	link_fail_left = 1;
	link_fail_errno = EACCES;
	CHECK_EQ(bfs_write(&w_link, 1), -EACCES, "link failure reported");
	CHECK_EQ(link_fail_left, 0, "link failure consumed");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "link temp cleaned");
	bfs_writer_close(&w_link);

	/* unlink: EINTR is retried. */
	char inj_unlink[BFS_PATH_MAX];
	snprintf(inj_unlink, sizeof inj_unlink, "%s/inj-unlink", dir);
	bfs_writer_ty w_unlink = {0};
	CHECK_EQ(bfs_writer_open(&w_unlink, inj_unlink), 0, "unlink writer open");
	unlink_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_unlink, 202), 0, "unlink EINTR retried");
	CHECK_EQ(unlink_eintr_left, 0, "unlink EINTR consumed");
	bfs_writer_close(&w_unlink);
	bfs_reader_ty r_unlink = {0};
	CHECK_EQ(bfs_reader_open(&r_unlink, inj_unlink), 0, "unlink reader open");
	CHECK(bfs_read_weak(&r_unlink, &value), "unlink reader reads");
	CHECK_EQ(value, 202, "unlink writer value visible");
	bfs_reader_close(&r_unlink);
	(void)unlink(inj_unlink);

	/* A stale-path lstat ENOENT detaches the mapping and the read reports
	 * the attach failure instead of serving the dead mapping. */
	char gone_path[BFS_PATH_MAX];
	snprintf(gone_path, sizeof gone_path, "%s/gone", dir);
	bfs_writer_ty w_gone = {0};
	CHECK_EQ(bfs_writer_open(&w_gone, gone_path), 0, "gone writer open");
	CHECK_EQ(bfs_write(&w_gone, 77), 0, "gone writer publishes 77");
	bfs_writer_close(&w_gone);
	bfs_reader_ty r_gone = {0};
	CHECK_EQ(bfs_reader_open(&r_gone, gone_path), 0, "gone reader open");
	CHECK(bfs_read_weak(&r_gone, &value), "gone reader attaches");
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_gone, &value), "gone reader repeats");
	(void)unlink(gone_path);
	errno = 0;
	CHECK(!bfs_read_weak(&r_gone, &value), "gone read fails");
	CHECK_EQ(errno, ENOENT, "gone read errno");
	CHECK(r_gone.map.m == NULL, "gone path detached the mapping");
	bfs_reader_close(&r_gone);

	/* fcntl failure is reported and the temp file cleaned. */
	char inj_fcntl[BFS_PATH_MAX];
	snprintf(inj_fcntl, sizeof inj_fcntl, "%s/inj-fcntl", dir);
	bfs_writer_ty w_fcntl = {0};
	CHECK_EQ(bfs_writer_open(&w_fcntl, inj_fcntl), 0, "fcntl writer open");
	last_tmp_name[0] = '\0';
	fcntl_fail_left = 1;
	fcntl_fail_errno = EINVAL;
	CHECK_EQ(bfs_write(&w_fcntl, 1), -EINVAL, "fcntl failure reported");
	CHECK_EQ(fcntl_fail_left, 0, "fcntl failure consumed");
	CHECK_EQ(access(last_tmp_name, F_OK), -1, "fcntl temp cleaned");
	bfs_writer_close(&w_fcntl);

	/* mkstemp failure inside create_file. */
	char inj_mkstemp[BFS_PATH_MAX];
	snprintf(inj_mkstemp, sizeof inj_mkstemp, "%s/inj-mkstemp", dir);
	bfs_writer_ty w_mkstemp = {0};
	CHECK_EQ(bfs_writer_open(&w_mkstemp, inj_mkstemp), 0, "mkstemp writer open");
	mkstemp_fail_left = 1;
	mkstemp_fail_errno = EACCES;
	CHECK_EQ(bfs_write(&w_mkstemp, 1), -EACCES, "mkstemp failure reported");
	CHECK_EQ(mkstemp_fail_left, 0, "mkstemp failure consumed");
	bfs_writer_close(&w_mkstemp);

	/* mkstemp ENAMETOOLONG branch through the internal helper (F12). */
	CHECK_EQ(bfs_internal_mkstemp(longpath), -1, "mkstemp overlong template");
	CHECK_EQ(errno, ENAMETOOLONG, "mkstemp overlong errno");

	/* Closing NULL and zeroed handles must not close fd 0. */
	int fd0_state = fcntl(0, F_GETFD);
	bfs_reader_close(NULL);
	bfs_writer_close(NULL);
	bfs_reader_ty zero_reader = {0};
	bfs_writer_ty zero_writer = {0};
	bfs_reader_close(&zero_reader);
	bfs_writer_close(&zero_writer);
	CHECK_EQ(fcntl(0, F_GETFD), fd0_state, "NULL/zeroed close leaves fd 0 alone");

	/* Legacy text: a sign is accepted, a non-numeric tail is not, and a
	 * short read is not trusted. */
	(void)unlink(path);
	CHECK_EQ(write_text(path, "+45000\n"), 0, "create signed legacy text");
	bfs_writer_ty w_signed = {0};
	CHECK_EQ(bfs_writer_open(&w_signed, path), 0, "signed writer open");
	CHECK_EQ(bfs_write(&w_signed, 303), 0, "writer recovers signed legacy text");
	bfs_writer_close(&w_signed);
	(void)unlink(path);

	CHECK_EQ(write_text(path, "-45000\n"), 0, "create negative legacy text");
	bfs_writer_ty w_negative = {0};
	CHECK_EQ(bfs_writer_open(&w_negative, path), 0, "negative writer open");
	CHECK_EQ(bfs_write(&w_negative, 304), 0, "writer recovers negative legacy text");
	bfs_writer_close(&w_negative);
	(void)unlink(path);

	/* A sign with no digits is not a legacy number. */
	CHECK_EQ(write_text(path, "-\n"), 0, "create sign-only legacy text");
	bfs_writer_ty w_signonly = {0};
	CHECK_EQ(bfs_writer_open(&w_signonly, path), 0, "sign-only writer open");
	CHECK_EQ(bfs_write(&w_signonly, 1), -EPROTO, "sign without digits refused");
	bfs_writer_close(&w_signonly);
	(void)unlink(path);
	CHECK_EQ(write_text(path, "-"), 0, "create bare-sign legacy text");
	bfs_writer_ty w_baresign = {0};
	CHECK_EQ(bfs_writer_open(&w_baresign, path), 0, "bare-sign writer open");
	CHECK_EQ(bfs_write(&w_baresign, 1), -EPROTO, "bare sign refused");
	bfs_writer_close(&w_baresign);
	(void)unlink(path);

	/* Trailing blanks of every accepted kind are allowed after the digits. */
	CHECK_EQ(write_text(path, "45000 \t\r\n"), 0, "create blank-tail legacy text");
	bfs_writer_ty w_blanktail = {0};
	CHECK_EQ(bfs_writer_open(&w_blanktail, path), 0, "blank-tail writer open");
	CHECK_EQ(bfs_write(&w_blanktail, 305), 0, "writer recovers blank-tail legacy text");
	bfs_writer_close(&w_blanktail);
	(void)unlink(path);

	CHECK_EQ(write_text(path, "45000x\n"), 0, "create bad legacy tail");
	bfs_writer_ty w_badtail = {0};
	CHECK_EQ(bfs_writer_open(&w_badtail, path), 0, "bad-tail writer open");
	CHECK_EQ(bfs_write(&w_badtail, 1), -EPROTO, "non-numeric legacy tail refused");
	bfs_writer_close(&w_badtail);
	(void)unlink(path);

	CHECK_EQ(write_text(path, "45000\n"), 0, "create short-read legacy text");
	read_short_left = 1;
	bfs_writer_ty w_shortread = {0};
	CHECK_EQ(bfs_writer_open(&w_shortread, path), 0, "short-read writer open");
	CHECK_EQ(bfs_write(&w_shortread, 1), -EPROTO, "short legacy read refused");
	CHECK_EQ(read_short_left, 0, "short read consumed");
	bfs_writer_close(&w_shortread);
	(void)unlink(path);

	/* A hard read failure while sniffing legacy text is not trusted. */
	CHECK_EQ(write_text(path, "45000\n"), 0, "create read-failure legacy text");
	read_fail_left = 1;
	read_fail_errno = EIO;
	bfs_writer_ty w_readfail = {0};
	CHECK_EQ(bfs_writer_open(&w_readfail, path), 0, "read-failure writer open");
	CHECK_EQ(bfs_write(&w_readfail, 1), -EPROTO, "legacy read failure refused");
	CHECK_EQ(read_fail_left, 0, "read failure consumed");
	bfs_writer_close(&w_readfail);
	(void)unlink(path);

	/* A stale file whose recovery open fails keeps the -EPROTO result. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create corrupt stub for open failure");
	if (fd >= 0) {
		char zeros[sizeof(bfs_internal_shm)] = {0};
		CHECK_EQ(real_write(fd, zeros, sizeof zeros), (ssize_t)sizeof zeros, "write corrupt stub");
		close(fd);
	}
	bfs_writer_ty w_openfail = {0};
	CHECK_EQ(bfs_writer_open(&w_openfail, path), 0, "open-failure writer open");
	open_fail_readonly_left = 1;
	open_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_openfail, 1), -EPROTO, "stale recoverable open failure keeps EPROTO");
	CHECK_EQ(open_fail_readonly_left, 0, "open failure consumed");
	bfs_writer_close(&w_openfail);
	(void)unlink(path);

	/* A stale lstat failure is propagated from unlink_stale. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create corrupt stub for lstat failure");
	if (fd >= 0) {
		char zeros[sizeof(bfs_internal_shm)] = {0};
		CHECK_EQ(real_write(fd, zeros, sizeof zeros), (ssize_t)sizeof zeros, "write lstat stub");
		close(fd);
	}
	bfs_writer_ty w_lstatfail = {0};
	CHECK_EQ(bfs_writer_open(&w_lstatfail, path), 0, "lstat-failure writer open");
	lstat_fail_left = 1;
	lstat_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_lstatfail, 1), -EIO, "stale lstat failure reported");
	CHECK_EQ(lstat_fail_left, 0, "stale lstat failure consumed");
	bfs_writer_close(&w_lstatfail);
	(void)unlink(path);

	/* A stale file whose fstat fails while it is being classified is not
	 * recoverable: the descriptor is closed and none is handed back. */
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text for fstat failure");
	int sr_fd = -2;
	int sr_fds = count_fds();
	fstat_fail_left = 1;
	fstat_fail_errno = EIO;
	CHECK(!bfs_internal_stale_recoverable(path, &sr_fd), "stale fstat failure is not recoverable");
	CHECK_EQ(sr_fd, -1, "stale fstat failure yields no fd");
	CHECK_EQ(fstat_fail_left, 0, "stale fstat failure consumed");
	CHECK_EQ(count_fds(), sr_fds, "stale fstat failure closes the fd");
	(void)unlink(path);

	/* A non-regular file is never recoverable, even when it opens fine. */
	char sr_fifo[BFS_PATH_MAX];
	snprintf(sr_fifo, sizeof sr_fifo, "%s/sr-fifo", dir);
	(void)unlink(sr_fifo);
	CHECK_EQ(mkfifo(sr_fifo, 0644), 0, "create fifo for stale check");
	int fifo_sr_fd = -2;
	CHECK(!bfs_internal_stale_recoverable(sr_fifo, &fifo_sr_fd), "fifo is not recoverable");
	CHECK_EQ(fifo_sr_fd, -1, "fifo yields no fd");
	(void)unlink(sr_fifo);

	/* A verification fstat failure after the stale check keeps the file. */
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text for verify fstat failure");
	struct stat verify_before;
	CHECK_EQ(stat(path, &verify_before), 0, "stat legacy text before verify");
	fstat_fail_skip = 1;
	fstat_fail_left = 1;
	fstat_fail_errno = EIO;
	CHECK_EQ(bfs_internal_unlink_stale(path), -EPROTO, "verify fstat failure is EPROTO");
	CHECK_EQ(fstat_fail_left, 0, "verify fstat failure consumed");
	struct stat verify_after;
	CHECK_EQ(stat(path, &verify_after), 0, "legacy text survives verify fstat failure");
	CHECK_EQ(verify_after.st_ino, verify_before.st_ino, "legacy text keeps its inode");
	(void)unlink(path);

	/* The path vanishing after the stale check but before removal is a
	 * mismatch (the fd pins the verified inode), reported as -EPROTO. */
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text for vanish-after-check");
	snprintf(replace_path, sizeof replace_path, "%s", path);
	replace_mode = 1;
	replace_left = 1;
	CHECK_EQ(bfs_internal_unlink_stale(path), -EPROTO, "vanished path is EPROTO");
	CHECK_EQ(replace_left, 0, "vanish-after-check exercised");
	replace_mode = 0;
	replace_path[0] = '\0';

	/* An unlink failure during stale recovery is reported and the file that
	 * was about to be removed is preserved. */
	CHECK_EQ(write_text(path, "45000\n"), 0, "create legacy text for unlink failure");
	struct stat unlink_before;
	CHECK_EQ(stat(path, &unlink_before), 0, "stat legacy text for unlink failure");
	bfs_writer_ty w_unlinkfail = {0};
	CHECK_EQ(bfs_writer_open(&w_unlinkfail, path), 0, "unlink-failure writer open");
	unlink_fail_left = 1;
	unlink_fail_errno = EIO;
	CHECK_EQ(bfs_write(&w_unlinkfail, 1), -EIO, "stale unlink failure reported");
	CHECK_EQ(unlink_fail_left, 0, "stale unlink failure consumed");
	bfs_writer_close(&w_unlinkfail);
	struct stat unlink_after;
	CHECK_EQ(stat(path, &unlink_after), 0, "stale file survives unlink failure");
	CHECK_EQ(unlink_after.st_ino, unlink_before.st_ino, "stale file keeps its inode");
	(void)unlink(path);

	/* A stale file that seems to vanish during recovery is retried: the
	 * writer recreates the counter instead of returning -ENOENT. The
	 * corrupt file is in fact still there, so the final result is -EPROTO
	 * and the file is preserved. */
	fd = real_open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	CHECK(fd >= 0, "create corrupt stub for stale-vanish");
	if (fd >= 0) {
		char zeros[sizeof(bfs_internal_shm)] = {0};
		CHECK_EQ(real_write(fd, zeros, sizeof zeros), (ssize_t)sizeof zeros, "write vanish stub");
		close(fd);
	}
	struct stat vanish_before;
	CHECK_EQ(stat(path, &vanish_before), 0, "stat vanish stub");
	bfs_writer_ty w_vanish = {0};
	CHECK_EQ(bfs_writer_open(&w_vanish, path), 0, "vanish writer open");
	last_tmp_name[0] = '\0';
	lstat_fail_left = 1;
	lstat_fail_errno = ENOENT;
	CHECK_EQ(bfs_write(&w_vanish, 1), -EPROTO, "stale vanish write is EPROTO");
	CHECK_EQ(lstat_fail_left, 0, "stale vanish lstat consumed");
	CHECK(last_tmp_name[0] != '\0', "stale vanish retried through create");
	struct stat vanish_after;
	CHECK_EQ(stat(path, &vanish_after), 0, "vanish stub preserved");
	CHECK_EQ(vanish_after.st_ino, vanish_before.st_ino, "vanish stub keeps its inode");
	bfs_writer_close(&w_vanish);
	(void)unlink(path);

	/* r. Retrying wrappers: one injected EINTR must be retried for the
	 * remaining syscalls (mmap, fchmod, link, lstat, mkstemp, read). */
	bfs_reader_ty r_mmap_eintr = {0};
	CHECK_EQ(bfs_reader_open(&r_mmap_eintr, inj_path), 0, "mmap EINTR reader open");
	mmap_eintr_left = 1;
	CHECK(bfs_read_weak(&r_mmap_eintr, &value), "mmap EINTR retried");
	CHECK_EQ(mmap_eintr_left, 0, "mmap EINTR consumed");
	CHECK_EQ(value, 101, "mmap EINTR value");
	bfs_reader_close(&r_mmap_eintr);

	char inj_chmod_eintr[BFS_PATH_MAX];
	snprintf(inj_chmod_eintr, sizeof inj_chmod_eintr, "%s/inj-chmod-eintr", dir);
	bfs_writer_ty w_chmod_eintr = {0};
	CHECK_EQ(bfs_writer_open(&w_chmod_eintr, inj_chmod_eintr), 0, "fchmod EINTR writer open");
	fchmod_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_chmod_eintr, 1), 0, "fchmod EINTR retried");
	CHECK_EQ(fchmod_eintr_left, 0, "fchmod EINTR consumed");
	bfs_writer_close(&w_chmod_eintr);
	(void)unlink(inj_chmod_eintr);

	char inj_link_eintr[BFS_PATH_MAX];
	snprintf(inj_link_eintr, sizeof inj_link_eintr, "%s/inj-link-eintr", dir);
	bfs_writer_ty w_link_eintr = {0};
	CHECK_EQ(bfs_writer_open(&w_link_eintr, inj_link_eintr), 0, "link EINTR writer open");
	link_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_link_eintr, 1), 0, "link EINTR retried");
	CHECK_EQ(link_eintr_left, 0, "link EINTR consumed");
	bfs_writer_close(&w_link_eintr);
	(void)unlink(inj_link_eintr);

	bfs_reader_ty r_lstat_eintr = {0};
	CHECK_EQ(bfs_reader_open(&r_lstat_eintr, inj_path), 0, "lstat EINTR reader open");
	CHECK(bfs_read_weak(&r_lstat_eintr, &value), "lstat EINTR reader attaches");
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_lstat_eintr, &value), "lstat EINTR reads repeat");
	lstat_eintr_left = 1;
	CHECK(bfs_read_weak(&r_lstat_eintr, &value), "lstat EINTR retried");
	CHECK_EQ(lstat_eintr_left, 0, "lstat EINTR consumed");
	CHECK_EQ(value, 101, "lstat EINTR value");
	bfs_reader_close(&r_lstat_eintr);

	/* Revalidate detaches when lstat reports ENOTDIR or ELOOP: the path no
	 * longer names the mapping, so the reader drops it and reports the
	 * attach error instead of reading the stale mapping. Restoring the path
	 * proves it can reattach afterwards. */
	char nd_dir[BFS_PATH_MAX];
	char nd_path[BFS_PATH_MAX];
	char nd_saved[BFS_PATH_MAX];
	snprintf(nd_dir, sizeof nd_dir, "%s/notdir", dir);
	snprintf(nd_path, sizeof nd_path, "%s/notdir/counter", dir);
	snprintf(nd_saved, sizeof nd_saved, "%s/notdir-saved", dir);
	(void)unlink(nd_path);
	(void)rmdir(nd_dir);
	CHECK_EQ(mkdir(nd_dir, 0755), 0, "create ENOTDIR counter dir");
	bfs_writer_ty w_nd = {0};
	CHECK_EQ(bfs_writer_open(&w_nd, nd_path), 0, "ENOTDIR writer open");
	CHECK_EQ(bfs_write(&w_nd, 55), 0, "ENOTDIR writer publishes 55");
	bfs_writer_close(&w_nd);
	bfs_reader_ty r_nd = {0};
	CHECK_EQ(bfs_reader_open(&r_nd, nd_path), 0, "ENOTDIR reader open");
	CHECK(bfs_read_weak(&r_nd, &value), "ENOTDIR reader attaches");
	CHECK_EQ(value, 55, "ENOTDIR reader sees 55");
	CHECK_EQ(rename(nd_dir, nd_saved), 0, "move ENOTDIR counter dir");
	CHECK_EQ(write_text(nd_dir, "not a directory\n"), 0, "replace dir with file");
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_nd, &value), "ENOTDIR stale reads repeat");
	errno = 0;
	CHECK(!bfs_read_weak(&r_nd, &value), "ENOTDIR read fails");
	CHECK_EQ(errno, ENOTDIR, "ENOTDIR errno");
	CHECK(r_nd.map.m == NULL, "ENOTDIR path detached the mapping");
	CHECK_EQ(unlink(nd_dir), 0, "remove plain file");
	CHECK_EQ(rename(nd_saved, nd_dir), 0, "restore ENOTDIR counter dir");
	CHECK(bfs_read_weak(&r_nd, &value), "ENOTDIR reader reattaches");
	CHECK_EQ(value, 55, "ENOTDIR reattach value");
	bfs_reader_close(&r_nd);
	(void)unlink(nd_path);
	(void)rmdir(nd_dir);

	char loop_dir[BFS_PATH_MAX];
	char loop_path[BFS_PATH_MAX];
	char loop_saved[BFS_PATH_MAX];
	snprintf(loop_dir, sizeof loop_dir, "%s/loopdir", dir);
	snprintf(loop_path, sizeof loop_path, "%s/loopdir/counter", dir);
	snprintf(loop_saved, sizeof loop_saved, "%s/loopdir-saved", dir);
	(void)unlink(loop_path);
	(void)rmdir(loop_dir);
	CHECK_EQ(mkdir(loop_dir, 0755), 0, "create ELOOP counter dir");
	bfs_writer_ty w_loop = {0};
	CHECK_EQ(bfs_writer_open(&w_loop, loop_path), 0, "ELOOP writer open");
	CHECK_EQ(bfs_write(&w_loop, 66), 0, "ELOOP writer publishes 66");
	bfs_writer_close(&w_loop);
	bfs_reader_ty r_loop = {0};
	CHECK_EQ(bfs_reader_open(&r_loop, loop_path), 0, "ELOOP reader open");
	CHECK(bfs_read_weak(&r_loop, &value), "ELOOP reader attaches");
	CHECK_EQ(value, 66, "ELOOP reader sees 66");
	/* A symlink loop in an intermediate component makes lstat itself fail
	 * with ELOOP (a loop at the final component is only a stat mismatch). */
	CHECK_EQ(rename(loop_dir, loop_saved), 0, "move ELOOP counter dir");
	CHECK_EQ(symlink("loopdir", loop_dir), 0, "create self-referential symlink");
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_loop, &value), "ELOOP stale reads repeat");
	errno = 0;
	CHECK(!bfs_read_weak(&r_loop, &value), "ELOOP read fails");
	CHECK_EQ(errno, ELOOP, "ELOOP errno");
	CHECK(r_loop.map.m == NULL, "ELOOP path detached the mapping");
	CHECK_EQ(unlink(loop_dir), 0, "remove symlink");
	CHECK_EQ(rename(loop_saved, loop_dir), 0, "restore ELOOP counter dir");
	CHECK(bfs_read_weak(&r_loop, &value), "ELOOP reader reattaches");
	CHECK_EQ(value, 66, "ELOOP reattach value");
	bfs_reader_close(&r_loop);
	(void)unlink(loop_path);
	(void)rmdir(loop_dir);

	char inj_mkstemp_eintr[BFS_PATH_MAX];
	snprintf(inj_mkstemp_eintr, sizeof inj_mkstemp_eintr, "%s/inj-mkstemp-eintr", dir);
	bfs_writer_ty w_mkstemp_eintr = {0};
	CHECK_EQ(bfs_writer_open(&w_mkstemp_eintr, inj_mkstemp_eintr), 0, "mkstemp EINTR writer open");
	mkstemp_eintr_left = 1;
	CHECK_EQ(bfs_write(&w_mkstemp_eintr, 1), 0, "mkstemp EINTR retried");
	CHECK_EQ(mkstemp_eintr_left, 0, "mkstemp EINTR consumed");
	bfs_writer_close(&w_mkstemp_eintr);
	(void)unlink(inj_mkstemp_eintr);

	(void)unlink(path);
	CHECK_EQ(write_text(path, "45000\n"), 0, "create read-EINTR legacy text");
	read_eintr_left = 1;
	bfs_writer_ty w_read_eintr = {0};
	CHECK_EQ(bfs_writer_open(&w_read_eintr, path), 0, "read EINTR writer open");
	CHECK_EQ(bfs_write(&w_read_eintr, 405), 0, "read EINTR retried");
	CHECK_EQ(read_eintr_left, 0, "read EINTR consumed");
	bfs_writer_close(&w_read_eintr);
	bfs_reader_ty r_read_eintr = {0};
	CHECK_EQ(bfs_reader_open(&r_read_eintr, path), 0, "read EINTR reader open");
	CHECK(bfs_read_weak(&r_read_eintr, &value), "read EINTR reader reads");
	CHECK_EQ(value, 405, "read EINTR recovered value");
	bfs_reader_close(&r_read_eintr);
	(void)unlink(path);

	/* s. Legacy text longer than BFS__LEGACY_MAX is not recovered. */
	static const char big_text[] = "123456789012345678901234567890123\n";
	(void)unlink(path);
	CHECK_EQ(write_text(path, big_text), 0, "create oversized legacy text");
	struct stat big_before;
	CHECK_EQ(stat(path, &big_before), 0, "stat oversized legacy text");
	bfs_writer_ty w_big = {0};
	CHECK_EQ(bfs_writer_open(&w_big, path), 0, "oversized writer open");
	CHECK_EQ(bfs_write(&w_big, 1), -EPROTO, "oversized legacy text refused");
	bfs_writer_close(&w_big);
	struct stat big_after;
	CHECK_EQ(stat(path, &big_after), 0, "oversized legacy text still exists");
	CHECK_EQ(big_after.st_ino, big_before.st_ino, "oversized legacy text kept");
	(void)unlink(path);

	/* t. A FIFO at the counter path is rejected and never unlinked. */
	char fifo_path[BFS_PATH_MAX];
	snprintf(fifo_path, sizeof fifo_path, "%s/fifo", dir);
	(void)unlink(fifo_path);
	CHECK_EQ(mkfifo(fifo_path, 0644), 0, "create fifo counter path");
	bfs_writer_ty w_fifo = {0};
	CHECK_EQ(bfs_writer_open(&w_fifo, fifo_path), 0, "fifo writer open");
	CHECK_EQ(bfs_write(&w_fifo, 1), -EPROTO, "fifo rejected as counter");
	bfs_writer_close(&w_fifo);
	struct stat fifo_st;
	CHECK_EQ(lstat(fifo_path, &fifo_st), 0, "fifo still exists");
	CHECK(S_ISFIFO(fifo_st.st_mode), "fifo not unlinked");
	(void)unlink(fifo_path);

	/* u. Attach/detach cycles: a reader reattaching to a replaced counter
	 * must not leak fds (every attach owns one). */
	char cycle_path[BFS_PATH_MAX];
	snprintf(cycle_path, sizeof cycle_path, "%s/cycle", dir);
	bfs_writer_ty w_cycle0 = {0};
	CHECK_EQ(bfs_writer_open(&w_cycle0, cycle_path), 0, "cycle seed writer open");
	CHECK_EQ(bfs_write(&w_cycle0, 0), 0, "cycle seed writer publishes 0");
	bfs_writer_close(&w_cycle0);
	bfs_reader_ty r_cycle = {0};
	CHECK_EQ(bfs_reader_open(&r_cycle, cycle_path), 0, "cycle reader open");
	CHECK(bfs_read_weak(&r_cycle, &value), "cycle reader attaches");
	int fds_before = count_fds();
	CHECK(fds_before > 0, "fd count available");
	int cycle_fail = 0;
	for (int i = 0; i < 100 && fds_before > 0; ++i) {
		if (!bfs_read_weak(&r_cycle, &value))
			++cycle_fail;
		(void)unlink(cycle_path);
		/* The stale-path check runs only after repeated unchanged
		 * reads: drain them, then the read must fail. */
		int stale_ok = 0;
		while (stale_ok <= BFS__STALE_TICKS && bfs_read_weak(&r_cycle, &value))
			++stale_ok;
		if (stale_ok > BFS__STALE_TICKS)
			++cycle_fail; /* never detached from the unlinked path */
		bfs_writer_ty w_cycle = {0};
		if (bfs_writer_open(&w_cycle, cycle_path) != 0 ||
		    bfs_write(&w_cycle, i) != 0)
			++cycle_fail;
		bfs_writer_close(&w_cycle);
		if (!bfs_read_weak(&r_cycle, &value) || value != i)
			++cycle_fail;
	}
	CHECK_EQ(cycle_fail, 0, "reattach cycles behave");
	CHECK_EQ(count_fds(), fds_before, "reattach cycles leak no fds");
	bfs_reader_close(&r_cycle);
	CHECK_EQ(count_fds(), fds_before - 1, "close releases the cycle fd");
	(void)unlink(cycle_path);

	/* v. The longest accepted path is BFS_PATH_MAX - 1 characters; one more
	 * is rejected (the check is len >= sizeof path). */
	char maxpath[BFS_PATH_MAX];
	size_t dir_len = strlen(dir);
	memset(maxpath, 'b', sizeof maxpath);
	maxpath[sizeof maxpath - 1] = '\0';
	memcpy(maxpath, dir, dir_len);
	maxpath[dir_len] = '/';
	CHECK_EQ(strlen(maxpath), BFS_PATH_MAX - 1, "boundary path length");
	bfs_writer_ty w_max = {0};
	CHECK_EQ(bfs_writer_open(&w_max, maxpath), 0, "boundary writer open");
	CHECK_EQ(bfs_write(&w_max, 91), 0, "boundary writer publishes");
	bfs_writer_close(&w_max);
	bfs_reader_ty r_max = {0};
	CHECK_EQ(bfs_reader_open(&r_max, maxpath), 0, "boundary reader open");
	CHECK(bfs_read_weak(&r_max, &value), "boundary reader reads");
	CHECK_EQ(value, 91, "boundary reader value");
	bfs_reader_close(&r_max);
	(void)unlink(maxpath);
	char toopath[BFS_PATH_MAX + 2];
	memcpy(toopath, maxpath, BFS_PATH_MAX - 1);
	toopath[BFS_PATH_MAX - 1] = 'c';
	toopath[BFS_PATH_MAX] = '\0';
	CHECK_EQ(strlen(toopath), BFS_PATH_MAX, "over-boundary path length");
	CHECK_EQ(bfs_reader_open(&r_max, toopath), -ENAMETOOLONG, "256-char path rejected");

	/* w. Cross-process writer/reader: a forked writer publishes a bounded
	 * sequence while the reader checks every observed value is in range and
	 * monotone, and that the final value is the last one published. */
	char stress_path[BFS_PATH_MAX];
	snprintf(stress_path, sizeof stress_path, "%s/stress", dir);
	bfs_writer_ty w_stress_seed = {0};
	CHECK_EQ(bfs_writer_open(&w_stress_seed, stress_path), 0, "stress seed writer open");
	CHECK_EQ(bfs_write(&w_stress_seed, 0), 0, "stress seed writer publishes 0");
	bfs_writer_close(&w_stress_seed);
	bfs_reader_ty r_stress = {0};
	CHECK_EQ(bfs_reader_open(&r_stress, stress_path), 0, "stress reader open");
	CHECK(bfs_read_weak(&r_stress, &value), "stress reader attaches");
	const int stress_last = 200;
	pid_t stress_pid = fork();
	CHECK(stress_pid >= 0, "stress fork");
	if (stress_pid == 0) {
		bfs_writer_ty w_child = {0};
		if (bfs_writer_open(&w_child, stress_path) != 0)
			_exit(20);
		for (int i = 1; i <= stress_last; ++i)
			if (bfs_write(&w_child, i) != 0)
				_exit(21);
		bfs_writer_close(&w_child);
		_exit(0);
	}
	int out_of_range = 0;
	int non_monotone = 0;
	int seen = 0;
	int64_t last = 0;
	long attempts = 0;
	while (stress_pid > 0 && attempts < 1000000 && last != stress_last) {
		++attempts;
		if (!bfs_read_weak(&r_stress, &value))
			continue;
		++seen;
		if (value < 0 || value > stress_last)
			++out_of_range;
		if (value < last)
			++non_monotone;
		last = value;
	}
	CHECK(seen > 0, "stress reader observed values");
	CHECK_EQ(out_of_range, 0, "stress values stay in range");
	CHECK_EQ(non_monotone, 0, "stress values are monotone");
	CHECK_EQ(last, stress_last, "stress final value matches the last write");
	if (stress_pid > 0) {
		int stress_status = 0;
		CHECK_EQ(waitpid(stress_pid, &stress_status, 0), stress_pid, "stress waitpid");
		CHECK(WIFEXITED(stress_status), "stress writer exits normally");
		CHECK_EQ(WIFEXITED(stress_status) ? WEXITSTATUS(stress_status) : -1, 0,
		         "stress writer succeeded");
	}
	bfs_reader_close(&r_stress);
	(void)unlink(stress_path);

	/* w2. One word per publish: every observed (value, seq) pair is
	 * consistent. The writer publishes value = i; the counter advances
	 * exactly once per publish (starting from the seed write, so
	 * counter == value + 1) and the version bump keeps the counter, so
	 * every observable word must satisfy that relation. */
	char pair_path[BFS_PATH_MAX];
	snprintf(pair_path, sizeof pair_path, "%s/pair", dir);
	bfs_writer_ty w_pair_seed = {0};
	CHECK_EQ(bfs_writer_open(&w_pair_seed, pair_path), 0, "pair seed writer open");
	CHECK_EQ(bfs_write(&w_pair_seed, 0), 0, "pair seed writer publishes 0");
	bfs_writer_close(&w_pair_seed);
	bfs_reader_ty r_pair = {0};
	CHECK_EQ(bfs_reader_open(&r_pair, pair_path), 0, "pair reader open");
	CHECK(bfs_read_weak(&r_pair, &value), "pair reader attaches");
	const int pair_last = 5000;
	pid_t pair_pid = fork();
	CHECK(pair_pid >= 0, "pair fork");
	if (pair_pid == 0) {
		bfs_writer_ty w_child = {0};
		if (bfs_writer_open(&w_child, pair_path) != 0)
			_exit(30);
		for (int i = 1; i <= pair_last; ++i)
			if (bfs_write(&w_child, i) != 0)
				_exit(31);
		bfs_writer_close(&w_child);
		_exit(0);
	}
	int pair_mismatch = 0;
	int pair_seen = 0;
	int64_t pair_last_value = 0;
	long pair_attempts = 0;
	while (pair_pid > 0 && pair_attempts < 1000000 && pair_last_value != pair_last) {
		++pair_attempts;
		uint64_t ps = 0;
		if (!bfs_read_weak_seq(&r_pair, &value, &ps))
			continue;
		++pair_seen;
		if (value + 1 != (int64_t)bfs_internal_seq_counter((uint32_t)ps))
			++pair_mismatch;
		if (value < pair_last_value)
			++pair_mismatch;
		pair_last_value = value;
	}
	CHECK(pair_seen > 0, "pair reader observed values");
	CHECK_EQ(pair_mismatch, 0, "every observed pair is consistent");
	CHECK_EQ(pair_last_value, pair_last, "pair reader reached the last value");
	if (pair_pid > 0) {
		int pair_status = 0;
		CHECK_EQ(waitpid(pair_pid, &pair_status, 0), pair_pid, "pair waitpid");
		CHECK(WIFEXITED(pair_status), "pair writer exits normally");
		CHECK_EQ(WIFEXITED(pair_status) ? WEXITSTATUS(pair_status) : -1, 0,
		         "pair writer succeeded");
	}
	bfs_reader_close(&r_pair);
	(void)unlink(pair_path);

	/* x. Counter wrap: the 24-bit counter wraps inside its field (the
	 * version is untouched), and readers accept by equality, not order. */
	char wrap_path[BFS_PATH_MAX];
	snprintf(wrap_path, sizeof wrap_path, "%s/wrap", dir);
	bfs_writer_ty w_wrap = {0};
	CHECK_EQ(bfs_writer_open(&w_wrap, wrap_path), 0, "wrap writer open");
	CHECK_EQ(bfs_write(&w_wrap, 1), 0, "wrap writer publishes 1");
	uint32_t wrap_seq0 = bfs_internal_pack_seq(peek_word(w_wrap.map.m));
	unsigned wrap_version = bfs_internal_seq_version(wrap_seq0);
	poke_word(w_wrap.map.m,
	          bfs_internal_pack((wrap_seq0 & ~(uint32_t)BFS__COUNTER_MASK) |
	                                (uint32_t)BFS__COUNTER_MASK,
	                            1));
	CHECK_EQ(bfs_write(&w_wrap, 2), 0, "wrap writer publishes 2");
	bfs_writer_close(&w_wrap);
	bfs_reader_ty r_wrap = {0};
	CHECK_EQ(bfs_reader_open(&r_wrap, wrap_path), 0, "wrap reader open");
	uint64_t wrap_seq = 1;
	CHECK(bfs_read_weak_seq(&r_wrap, &value, &wrap_seq), "wrap read succeeds");
	CHECK_EQ(value, 2, "wrap read value");
	CHECK_EQ(bfs_internal_seq_counter((uint32_t)wrap_seq), 0, "counter wrapped to zero");
	CHECK_EQ(bfs_internal_seq_version((uint32_t)wrap_seq),
	         (wrap_version + 1) & 0xFFu, "counter wrap kept the version");
	bfs_reader_close(&r_wrap);
	(void)unlink(wrap_path);

	/* y. A writer that died mid-write leaves a consistent word: the last
	 * published value with its counter. No repair is needed; the next write
	 * bumps the version and publishes normally. */
	char died_path[BFS_PATH_MAX];
	snprintf(died_path, sizeof died_path, "%s/died", dir);
	bfs_writer_ty w_died = {0};
	CHECK_EQ(bfs_writer_open(&w_died, died_path), 0, "died writer open");
	CHECK_EQ(bfs_write(&w_died, 10), 0, "died writer publishes 10");
	uint32_t died_seq = bfs_internal_pack_seq(peek_word(w_died.map.m));
	/* The word a writer leaves between its version bump and its publish. */
	poke_word(w_died.map.m,
	          bfs_internal_pack(died_seq + (uint32_t)BFS__VERSION_ONE, 10));
	bfs_writer_close(&w_died);
	bfs_reader_ty r_died = {0};
	CHECK_EQ(bfs_reader_open(&r_died, died_path), 0, "died reader open");
	uint64_t died_seq_seen = 0;
	CHECK(bfs_read_weak_seq(&r_died, &value, &died_seq_seen), "died reader reads");
	CHECK_EQ(value, 10, "died reader sees the last published value");
	bfs_writer_ty w_died2 = {0};
	CHECK_EQ(bfs_writer_open(&w_died2, died_path), 0, "second died writer open");
	CHECK_EQ(bfs_write(&w_died2, 20), 0, "second died writer publishes 20");
	bfs_writer_close(&w_died2);
	CHECK(bfs_read_weak_seq(&r_died, &value, &died_seq_seen), "died reader recovers");
	CHECK_EQ(value, 20, "died reader sees the new value");
	CHECK_EQ(bfs_internal_seq_counter((uint32_t)died_seq_seen), 2, "counter advanced once");
	CHECK_EQ(bfs_internal_seq_version((uint32_t)died_seq_seen), 3, "version advanced twice");
	bfs_reader_close(&r_died);
	(void)unlink(died_path);

	/* y2. Version continuity: the version changes on every write, a reader
	 * treats that as a new epoch (its stale counter resets), and a normal
	 * write/read loop never spends an lstat. */
	char epoch_path[BFS_PATH_MAX];
	snprintf(epoch_path, sizeof epoch_path, "%s/epoch", dir);
	bfs_writer_ty w_epoch = {0};
	bfs_reader_ty r_epoch = {0};
	CHECK_EQ(bfs_writer_open(&w_epoch, epoch_path), 0, "epoch writer open");
	CHECK_EQ(bfs_write(&w_epoch, 1), 0, "epoch writer publishes 1");
	CHECK_EQ(bfs_reader_open(&r_epoch, epoch_path), 0, "epoch reader open");
	uint64_t epoch_seq = 0;
	CHECK(bfs_read_weak_seq(&r_epoch, &value, &epoch_seq), "epoch reader attaches");
	CHECK_EQ(bfs_internal_seq_version((uint32_t)epoch_seq), 1, "first publish is version 1");
	CHECK_EQ(bfs_internal_seq_counter((uint32_t)epoch_seq), 1, "first publish is counter 1");
	CHECK_EQ(bfs_write(&w_epoch, 2), 0, "epoch writer publishes 2");
	uint64_t epoch_seq2 = 0;
	CHECK(bfs_read_weak_seq(&r_epoch, &value, &epoch_seq2), "epoch reader reads 2");
	CHECK_EQ(bfs_internal_seq_version((uint32_t)epoch_seq2), 2, "second publish is version 2");
	CHECK_EQ(bfs_internal_seq_counter((uint32_t)epoch_seq2), 2, "second publish is counter 2");
	int epoch_stats = lstat_calls;
	for (int i = 0; i < 64; ++i) {
		CHECK_EQ(bfs_write(&w_epoch, i), 0, "normal write");
		CHECK(bfs_read_weak(&r_epoch, &value), "normal read");
	}
	CHECK_EQ(lstat_calls, epoch_stats, "normal read/write loop stats nothing");
	/* Three unchanged reads cost exactly one lstat, spent on the next
	 * read (the mapping is still current, so it is kept). */
	for (int i = 0; i < BFS__STALE_TICKS; ++i)
		CHECK(bfs_read_weak(&r_epoch, &value), "quiescent read");
	CHECK_EQ(lstat_calls, epoch_stats, "no lstat before the threshold");
	CHECK(bfs_read_weak(&r_epoch, &value), "read after the threshold");
	CHECK_EQ(lstat_calls, epoch_stats + 1, "threshold costs exactly one lstat");
	/* A version bump in the mapping resets the counter: two more unchanged
	 * reads must not stat. */
	uint64_t epoch_word = peek_word(w_epoch.map.m);
	poke_word(w_epoch.map.m,
	          bfs_internal_pack(
	              bfs_internal_seq_version_next(bfs_internal_pack_seq(epoch_word)),
	              bfs_internal_pack_value(epoch_word)));
	CHECK(bfs_read_weak(&r_epoch, &value), "read after epoch bump");
	CHECK(bfs_read_weak(&r_epoch, &value), "second read after epoch bump");
	CHECK_EQ(lstat_calls, epoch_stats + 1, "epoch change reset the stale counter");
	bfs_writer_close(&w_epoch);
	bfs_reader_close(&r_epoch);
	(void)unlink(epoch_path);

	/* z. A path under a missing directory exhausts the create/attach retry
	 * loop and reports -ENOENT instead of spinning. */
	char missing_path[BFS_PATH_MAX];
	snprintf(missing_path, sizeof missing_path, "%s/no-such-dir/counter", dir);
	bfs_writer_ty w_missing = {0};
	CHECK_EQ(bfs_writer_open(&w_missing, missing_path), 0, "missing-dir writer open");
	CHECK_EQ(bfs_write(&w_missing, 1), -ENOENT, "missing-dir write is -ENOENT");
	bfs_writer_close(&w_missing);

	/* Cleanup. */
	(void)unlink(inj_path);
	(void)unlink(path);
	(void)unlink(other);
	(void)unlink(linkpath);
	(void)unlink(eintr_path);
	(void)rmdir(subdir);
	(void)rmdir(dir);

	printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "all passed",
	       failures, failures == 1 ? "" : "s");
	return failures ? 1 : 0;
}

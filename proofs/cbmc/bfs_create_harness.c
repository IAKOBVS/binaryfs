/* CBMC harness: bfs_internal_create_file's file-publication protocol.
 *
 * The real filesystem is not modelable by CBMC, so the syscalls the function
 * uses are replaced by stubs (macros applied after the system headers are
 * parsed). The stubs record what the production code did:
 *   - on every path after a successful mkstemp: the temp name is unlinked
 *     exactly once and the temp fd is closed exactly once;
 *   - on mkstemp failure: neither happens;
 *   - on success (rc == 0): the bytes handed to write() are exactly one
 *     24-byte counter header with the current magic and the argument value.
 * link()'s EEXIST is treated as success by the code: the path already
 * exists and the caller's re-attach validates it, so it is modeled as such.
 */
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
#include <unistd.h>

#include "cprover_stubs.h"

extern int __VERIFIER_nondet_int(void);
extern long __VERIFIER_nondet_long(void);

static int stub_mkstemp_fd;
static long stub_write_ret;
static int stub_fchmod_ret;
static int stub_fsync_ret;
static int stub_link_ret;
static int stub_fcntl_ret;
static int stub_errno;

static int unlink_calls;
static int close_calls;

static unsigned char captured[32];
static size_t captured_len;

static int
stub_mkstemp(char *tmpl)
{
	(void)tmpl;
	if (stub_mkstemp_fd < 0)
		errno = EACCES; /* a failed mkstemp always sets errno */
	return stub_mkstemp_fd;
}
static int
stub_fcntl(int fd, int cmd, int arg)
{
	(void)fd;
	(void)cmd;
	(void)arg;
	if (stub_fcntl_ret < 0)
		errno = stub_errno;
	return stub_fcntl_ret;
}
static long
stub_write(int fd, const void *buf, size_t len)
{
	(void)fd;
	if (len <= sizeof captured) {
		memcpy(&captured, buf, len);
		captured_len = len;
	}
	if (stub_write_ret < 0)
		errno = stub_errno;
	return stub_write_ret;
}
static int
stub_fchmod(int fd, mode_t mode)
{
	(void)fd;
	(void)mode;
	if (stub_fchmod_ret < 0)
		errno = stub_errno;
	return stub_fchmod_ret;
}
static int
stub_fsync(int fd)
{
	(void)fd;
	if (stub_fsync_ret < 0)
		errno = stub_errno;
	return stub_fsync_ret;
}
static int
stub_link(const char *oldpath, const char *newpath)
{
	(void)oldpath;
	(void)newpath;
	if (stub_link_ret < 0)
		errno = stub_errno;
	return stub_link_ret;
}
static int
stub_unlink(const char *path)
{
	(void)path;
	++unlink_calls;
	return 0;
}
/* CBMC 6.11's vsnprintf model does not implement %s (it fills the buffer
 * with nondet bytes), so the single call site is modeled faithfully here:
 * snprintf(tmp, sizeof tmp, "%s.XXXXXX", path), with snprintf truncation. */
static int
stub_snprintf(char *buf, size_t size, const char *fmt, ...)
{
	static const char suffix[] = ".XXXXXX";
	va_list ap;
	(void)fmt;
	va_start(ap, fmt);
	const char *path = va_arg(ap, const char *);
	va_end(ap);
	size_t plen = strlen(path);
	size_t total = plen + sizeof suffix - 1;
	size_t i = 0;
	if (size > 0) {
		for (; i < plen && i < size - 1; ++i)
			buf[i] = path[i];
		for (size_t j = 0; j < sizeof suffix - 1 && i < size - 1; ++j)
			buf[i++] = suffix[j];
		buf[i] = '\0';
	}
	return (int)total;
}
static mode_t
stub_umask(mode_t mask)
{
	(void)mask;
	return 022;
}
static int
stub_close(int fd)
{
	(void)fd;
	++close_calls;
	return 0;
}

#define mkstemp stub_mkstemp
#define fcntl stub_fcntl
#define write stub_write
#define fchmod stub_fchmod
#define fsync stub_fsync
#define link stub_link
#define unlink stub_unlink
#define close stub_close
#define umask stub_umask
#define snprintf stub_snprintf

#define BFS_PATH_MAX 32 /* documented knob: keeps snprintf small */
#include "binaryfs.h"

int
main(void)
{
	stub_mkstemp_fd = __VERIFIER_nondet_int();
	stub_write_ret = __VERIFIER_nondet_long();
	stub_fchmod_ret = __VERIFIER_nondet_int();
	stub_fsync_ret = __VERIFIER_nondet_int();
	stub_link_ret = __VERIFIER_nondet_int();
	stub_fcntl_ret = __VERIFIER_nondet_int();
	stub_errno = __VERIFIER_nondet_int();
	__CPROVER_assume(stub_errno > 0 && stub_errno < 4096);
	__CPROVER_assume(stub_errno != EINTR); /* no signal-interrupted retries */
	int64_t value = __VERIFIER_nondet_long();

	int rc = bfs_internal_create_file("/tmp/c.bfs", value);

	if (stub_mkstemp_fd < 0) {
		__CPROVER_assert(rc != 0, "mkstemp failure is reported");
		__CPROVER_assert(unlink_calls == 0 && close_calls == 0,
		                 "no temp name and no fd on mkstemp failure");
	} else {
		__CPROVER_assert(unlink_calls == 1,
		                 "temp name unlinked exactly once");
		__CPROVER_assert(close_calls == 1, "temp fd closed exactly once");
	}
	bfs_internal_shm h = {0};
	if (captured_len == sizeof h)
		memcpy(&h, captured, sizeof h);
	if (rc == 0) {
		__CPROVER_assert(stub_mkstemp_fd >= 0,
		                 "success implies a temp file was created");
		__CPROVER_assert(captured_len == sizeof h,
		                 "published content is one 24-byte counter");
		__CPROVER_assert(h.magic == BFS__MAGIC_CURRENT,
		                 "published magic is current");
		__CPROVER_assert(h.value == value,
		                 "published value is the argument");
	}
	return 0;
}

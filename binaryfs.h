/* One counter per file, shared through mmap. 64-bit Linux, C11.
 *
 * The API does all opening, retrying and reopening; EINTR is retried internally.
 * The format is versioned by the magic word: each layout version has its own
 * magic value, and a counter whose magic this build does not know is rejected
 * (EPROTO) and left in place. The file has a fixed little-endian byte order
 * (the V2 magic's bytes are 'A' 'M' 'T' 'C' 'T' 'R' 'I' '2'); the host order
 * is detected at compile time and a mismatched host swaps each word at the
 * pack/unpack boundary, around the single atomic load/store. Sharing a live
 * counter between machines is not supported: mmap, flock and the inode
 * identity check are same-machine anyway.
 *
 * A handle belongs to one thread. Do not fork without exec while a writer is open.
 * Never truncate a live counter file: a mapped process can receive SIGBUS.
 * The mapping is validated when it is attached (an fstat of the fd that
 * anchors the mapped inode); a reader that returns the same seq several times
 * in a row then makes one lstat to notice a replaced path, so the common path
 * does no stat at all. A truncate that lands before that check can still
 * fault, and no signal handler is installed. A writer replaces a counter by
 * linking a new file into place, never by truncating it.
 * Header-only; no include-order requirements.
 *
 * Readers use bfs_read_weak, which never blocks: it returns the last value
 * written, or false while the file is unavailable and the caller retries later.
 * The value and its sequence number live in one atomic word, so a reader needs
 * exactly one load and always returns a value and seq from the same write.
 * Every write advances the seq; bfs_read_weak_seq exposes it so a reader can
 * detect a dead or hung writer (an unchanged seq over several reads).
 *
 * The value is a uint32_t; the int64_t API rejects values outside
 * [0, UINT32_MAX] with -ERANGE. The seq is (version << 24) | counter: a 24-bit
 * counter that wraps after ~194 days at 1 Hz and an 8-bit write version that
 * aliases after 256 writes. Seq values are for equality comparison only
 * (heartbeat, stale detection), never for ordering.
 *
 * No heap use: the caller declares the handle. Its fields are implementation
 * details, not an API: the only exception is map.path, the NUL-terminated path
 * recorded in the handle (empty before open and after close), which consumers
 * and tests may inspect. Everything else is private and may change. While
 * attached, a handle owns an fd (readers too: it pins the mapped inode's
 * identity); closing the handle releases it.
 *
 * Zero-initialise it before the first open (bfs_reader_ty r = {0};), then open
 * it once. Do not copy it. A handle must be closed before it can be opened
 * again: reopening returns -EBUSY. */
#ifndef BFS_H
#define BFS_H
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Private names: public headers included next to this one define their own
 * likely/unlikely, possibly with different expansions. */
#ifndef BFS_LIKELY
#	if defined __glibc_unlikely && defined __glibc_likely
#		define BFS_LIKELY(x)   __glibc_likely(x)
#		define BFS_UNLIKELY(x) __glibc_unlikely(x)
#	elif (defined __GNUC__ && __GNUC__ >= 3) || defined __clang__
#		define BFS_LIKELY(x)   __builtin_expect(!!(x), 1)
#		define BFS_UNLIKELY(x) __builtin_expect(!!(x), 0)
#	else
#		define BFS_LIKELY(x)   (x)
#		define BFS_UNLIKELY(x) (x)
#	endif
#endif /* BFS_LIKELY */

/* Debug-only contract checks. Disabled by default; test and debug builds opt
 * in with ENABLE_ASSERTS, release builds never do. The condition is evaluated
 * exactly once when enabled and not at all otherwise, so it must be free of
 * side effects. A failure reports file:line:function and the expression, then
 * aborts. Misuse that the API already reports as an error (NULL or empty
 * arguments, an overlong path, an open handle) stays error handling, not an
 * assertion: those returns are part of the documented contract. */
#if defined(ENABLE_ASSERTS)
#	define BFS_ASSERT(cond)                                                     \
		do {                                                                \
			if (!(cond)) {                                              \
				fprintf(stderr, "%s:%d: %s: assertion failed: %s\n", \
				        __FILE__, __LINE__, __func__, #cond);        \
				abort();                                            \
			}                                                           \
		} while (0)
#else
#	define BFS_ASSERT(cond) ((void)0)
#endif

/* ---- types ---- */

/* Longest path, including the terminating NUL. May be defined before inclusion. */
#ifndef BFS_PATH_MAX
#	define BFS_PATH_MAX 256
#endif

typedef struct {
	/* Version tag (see BFS__MAGIC_*), stored natively so it also proves
	 * the creator's endianness. */
	uint64_t magic;
	/* (seq << 32) | value, published by one atomic store. The low 32 bits
	 * are the uint32_t value, the high 32 bits the seq
	 * ((version << 24) | counter). One word means a reader can never pair
	 * a value with another write's seq. The version is bumped at every
	 * write start, the counter at every publish; neither field ever
	 * carries into the other. */
	_Atomic uint64_t packed;
	/* Reserved for a future version; always zero in this one. */
	uint64_t reserved;
} bfs_internal_shm;

/* Size of one counter, i.e. of every mapping this header creates. */
#define BFS__COUNTER_SIZE (sizeof(bfs_internal_shm))

typedef struct {
	char path[BFS_PATH_MAX];
	bfs_internal_shm *m; /* NULL until attached */
	int fd; /* kept while mapped: anchors the inode's identity; the
	         * writer also holds the lock through it */
	dev_t dev; /* identity of the mapped inode, cached at attach so the */
	ino_t ino; /* reader's stale-path check needs one lstat, no fstat */
} bfs_internal_map;

typedef struct {
	bfs_internal_map map;
	/* Stale-path check state: the last seq returned and how many
	 * consecutive reads repeated it. After BFS__STALE_TICKS the next read
	 * does one lstat before touching the mapping. Any seq change (the
	 * version bump at a write start or the counter at a publish) resets
	 * the count. */
	uint32_t last_seq;
	unsigned same_reads;
} bfs_reader_ty;
typedef struct {
	bfs_internal_map map;
} bfs_writer_ty;

/* ---- API ---- */

/* Record the path in the caller's handle; no file access. The path is copied.
 * Returns 0, -EINVAL (bad argument), -ENAMETOOLONG or -EBUSY (already open). */
static inline int
bfs_reader_open(bfs_reader_ty *r, const char *path);
static inline int
bfs_writer_open(bfs_writer_ty *w, const char *path);

/* One attempt, never waits. false: not available now, the caller retries;
 * errno holds the cause and *value is left untouched. */
static inline bool
bfs_read_weak(bfs_reader_ty *r, int64_t *value);

/* Same, also returning the writer's sequence number (uint32_t, zero-extended:
 * (version << 24) | counter). seq changes on every bfs_write; a caller can
 * treat an unchanged seq over several reads as a dead or hung writer
 * (heartbeat). Compare seq for equality only, never order.
 */
static inline bool
bfs_read_weak_seq(bfs_reader_ty *r, int64_t *value, uint64_t *seq);

/* Returns 0 or -errno (-EBUSY: another writer; -ERANGE: value outside
 * [0, UINT32_MAX]). Never waits for a condition; each call retries whatever
 * failed before, so just call again next period. */
static inline int
bfs_write(bfs_writer_ty *w, int64_t value);

static inline void
bfs_reader_close(bfs_reader_ty *r);
static inline void
bfs_writer_close(bfs_writer_ty *w); /* leaves the file in place */

/* ---- implementation ---- */

/* ---- byte order ---- */

/* The counter file has ONE defined byte order - little-endian - whatever the
 * host. The 8 magic bytes on disk are 'A' 'M' 'T' 'C' 'T' 'R' 'I' '2' (V2;
 * V1 ends in '1' and is native-order legacy). The host order is detected at
 * compile time; a host of the other order swaps each 64-bit word at the
 * pack/unpack boundary, around the one native atomic load or store (never
 * inside it), so a reader still loads a single word and no torn pair comes
 * back. Sharing a live counter between machines of different endianness is
 * NOT supported: mmap, flock and the stale-path inode check are
 * same-machine anyway. */
#define BFS__ORDER_LITTLE 1
#define BFS__ORDER_BIG 2
#define BFS__FILE_ORDER BFS__ORDER_LITTLE

/* -DBFS__FORCE_BYTE_ORDER=big|little (or =2|=1) overrides the detection so
 * the swap path can be exercised on any host. */
#if defined(BFS__FORCE_BYTE_ORDER)
#	define big BFS__ORDER_BIG
#	define little BFS__ORDER_LITTLE
#	define BFS__BYTE_ORDER_FORCED 1
#	if BFS__FORCE_BYTE_ORDER == big
#		define BFS__HOST_ORDER BFS__ORDER_BIG
#	elif BFS__FORCE_BYTE_ORDER == little
#		define BFS__HOST_ORDER BFS__ORDER_LITTLE
#	else
#		define BFS__HOST_ORDER 0
#	endif
#	undef big
#	undef little
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#	define BFS__HOST_ORDER BFS__ORDER_LITTLE
#	define BFS__BYTE_ORDER_FORCED 0
#elif defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#	define BFS__HOST_ORDER BFS__ORDER_BIG
#	define BFS__BYTE_ORDER_FORCED 0
#else
#	define BFS__HOST_ORDER 0
#	define BFS__BYTE_ORDER_FORCED 0
#endif
_Static_assert(BFS__HOST_ORDER != 0,
               "binaryfs: byte order not detected; define BFS__FORCE_BYTE_ORDER=little|big");

/* 1 when the host must swap words at the file boundary. */
#define BFS__FILE_SWAPS (BFS__HOST_ORDER != BFS__FILE_ORDER)

static inline uint64_t
bfs_internal_bswap64(uint64_t v)
{
	return ((v & UINT64_C(0x00000000000000ff)) << 56) |
	       ((v & UINT64_C(0x000000000000ff00)) << 40) |
	       ((v & UINT64_C(0x0000000000ff0000)) << 24) |
	       ((v & UINT64_C(0x00000000ff000000)) << 8) |
	       ((v & UINT64_C(0x000000ff00000000)) >> 8) |
	       ((v & UINT64_C(0x0000ff0000000000)) >> 24) |
	       ((v & UINT64_C(0x00ff000000000000)) >> 40) |
	       ((v & UINT64_C(0xff00000000000000)) >> 56);
}

/* Host word <-> file word. Applied around the atomic, never inside it. */
static inline uint64_t
bfs_internal_from_file(uint64_t v)
{
#if BFS__FILE_SWAPS
	return bfs_internal_bswap64(v);
#else
	return v;
#endif
}

static inline uint64_t
bfs_internal_to_file(uint64_t v)
{
	return bfs_internal_from_file(v); /* the swap is its own inverse */
}

/* Magic values are version tags, written in the file byte order. V1 is the
 * 24-byte seqlock counter (int64 value + uint64 seq, native-order legacy);
 * V2 is the 24-byte packed counter (one atomic word, see
 * bfs_internal_shm). */
#define BFS__MAGIC_V1 UINT64_C(0x3149525443544d41)
#define BFS__MAGIC_V2 UINT64_C(0x3249525443544d41)
#define BFS__MAGIC_CURRENT BFS__MAGIC_V2
/* Compatibility alias for callers written before the versioning. */
#define BFS__MAGIC BFS__MAGIC_CURRENT

/* Returns the format version encoded in a raw magic word, or 0 if this build
 * does not understand it (unknown version or foreign endianness). */
static inline unsigned
bfs_internal_magic_version(uint64_t raw)
{
	if (raw == BFS__MAGIC_V1)
		return 1u;
	if (raw == BFS__MAGIC_V2)
		return 2u;
	return 0;
}

/* Attach-time magic policy: V2 is the current file format, compared in file
 * order; V1 is the native-order legacy format, accepted by writers only
 * (they upgrade it) and rejected by readers (they would misread its two
 * words as one packed word). */
static inline bool
bfs_internal_magic_ok(uint64_t raw, bool writer)
{
	if (raw == BFS__MAGIC_V1)
		return writer;
	return bfs_internal_magic_version(bfs_internal_from_file(raw)) == 2u;
}

/* Longest legacy text counter worth recognising, e.g. "-9223372036854775808\n". */
#define BFS__LEGACY_MAX 32

/* Consecutive reads returning an unchanged seq before the reader spends one
 * lstat on the path to notice a replacement (see bfs_internal_stale_check).
 * Compile-time configurable; 0 checks on every read. */
#ifndef BFS__STALE_TICKS
#	define BFS__STALE_TICKS 3
#endif

/* Packed word layout: (seq << 32) | value, with seq = (version << 24) |
 * counter. The value is the low half, so a reader extracts both halves from
 * the one word it loaded. The version is bumped at every write start (8 bits,
 * aliasing after 256 writes), the counter at every publish (24 bits, wrapping
 * after ~194 days at 1 Hz). Counter increments are masked to their field: a
 * carry never changes the version. */
#define BFS__VALUE_MASK UINT64_C(0xFFFFFFFF)
#define BFS__COUNTER_MASK UINT64_C(0xFFFFFF)
#define BFS__VERSION_MASK UINT64_C(0xFF)
#define BFS__VERSION_ONE UINT64_C(0x1000000) /* in seq */
#define BFS__VERSION_STEP (BFS__VERSION_ONE << 32) /* in packed */

static inline uint64_t
bfs_internal_pack(uint32_t seq, uint32_t value)
{
	return ((uint64_t)seq << 32) | value;
}

static inline uint32_t
bfs_internal_pack_seq(uint64_t packed)
{
	return (uint32_t)(packed >> 32);
}

static inline uint32_t
bfs_internal_pack_value(uint64_t packed)
{
	return (uint32_t)packed;
}

static inline uint32_t
bfs_internal_seq_counter(uint32_t seq)
{
	return seq & (uint32_t)BFS__COUNTER_MASK;
}

static inline unsigned
bfs_internal_seq_version(uint32_t seq)
{
	return (unsigned)(seq >> 24);
}

/* The next version, wrapping inside its 8-bit field: the counter is
 * preserved. */
static inline uint32_t
bfs_internal_seq_version_next(uint32_t seq)
{
	return (seq & ~((uint32_t)BFS__VERSION_MASK << 24)) |
	       ((((seq >> 24) + 1) & (uint32_t)BFS__VERSION_MASK) << 24);
}

/* The next counter, wrapping inside its 24-bit field: the version is
 * preserved even when the counter carries out. */
static inline uint32_t
bfs_internal_seq_next(uint32_t seq)
{
	return (seq & ~(uint32_t)BFS__COUNTER_MASK) |
	       (uint32_t)(((uint64_t)seq + 1) & BFS__COUNTER_MASK);
}

/* int64_t/uint64_t are not necessarily long long (on LP64 they are long), so
 * check the type actually used, not a fixed one. Lock-freeness is required
 * for correctness, and the counter is shared through MAP_SHARED memory
 * between processes, so the atomics must also be address-free (C11 7.17.5);
 * no macro reports that, but the supported 64-bit Linux targets are. */
#define BFS__ATOMIC_LOCK_FREE(t)                                               \
	_Generic((t)0,                                                        \
	         char: ATOMIC_CHAR_LOCK_FREE,                                  \
	         signed char: ATOMIC_CHAR_LOCK_FREE,                           \
	         unsigned char: ATOMIC_CHAR_LOCK_FREE,                         \
	         short: ATOMIC_SHORT_LOCK_FREE,                                \
	         unsigned short: ATOMIC_SHORT_LOCK_FREE,                       \
	         int: ATOMIC_INT_LOCK_FREE,                                    \
	         unsigned int: ATOMIC_INT_LOCK_FREE,                           \
	         long: ATOMIC_LONG_LOCK_FREE,                                  \
	         unsigned long: ATOMIC_LONG_LOCK_FREE,                         \
	         long long: ATOMIC_LLONG_LOCK_FREE,                            \
	         unsigned long long: ATOMIC_LLONG_LOCK_FREE,                   \
	         default: 0)
_Static_assert(BFS__ATOMIC_LOCK_FREE(int64_t) == 2, "need lock-free int64 atomics");
_Static_assert(BFS__ATOMIC_LOCK_FREE(uint64_t) == 2, "need lock-free uint64 atomics");
_Static_assert(sizeof(void *) == 8, "64-bit targets only");
_Static_assert(BFS__COUNTER_SIZE == 24, "layout");


/* Syscall wrappers that retry while a signal interrupts them. close() is not
 * retried: on Linux the fd state after EINTR is unspecified. */
static inline int
bfs_internal_open(const char *path, int flags)
{
	int fd;
	do
		fd = open(path, flags);
	while (fd < 0 && errno == EINTR);
	return fd;
}

static inline int
bfs_internal_flock_ex_nb(int fd)
{
	int rc;
	do
		rc = flock(fd, LOCK_EX | LOCK_NB);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline int
bfs_internal_fstat(int fd, struct stat *st)
{
	int rc;
	do
		rc = fstat(fd, st);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline void *
bfs_internal_mmap(size_t len, int prot, int fd)
{
	void *p;
	do
		p = mmap(NULL, len, prot, MAP_SHARED, fd, 0);
	while (p == MAP_FAILED && errno == EINTR);
	return p;
}

static inline ssize_t
bfs_internal_write(int fd, const void *buf, size_t len)
{
	ssize_t n;
	do
		n = write(fd, buf, len);
	while (n < 0 && errno == EINTR);
	return n;
}

static inline int
bfs_internal_fchmod(int fd, mode_t mode)
{
	int rc;
	do
		rc = fchmod(fd, mode);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline int
bfs_internal_fsync(int fd)
{
	int rc;
	do
		rc = fsync(fd);
	while (rc < 0 && errno == EINTR);
	return rc;
}

/* mkstemp creates 0600; widen it to the counter's shared-read mode while
 * keeping the caller's umask restrictions. umask() is process-wide, so the
 * read and restore are one brief window (handles are per thread and the
 * daemons are single-threaded). */
static inline mode_t
bfs_internal_file_mode(void)
{
	mode_t mask = umask(0);
	umask(mask);
	return 0644 & ~mask;
}

static inline int
bfs_internal_link(const char *oldpath, const char *newpath)
{
	int rc;
	do
		rc = link(oldpath, newpath);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline int
bfs_internal_unlink(const char *path)
{
	int rc;
	do
		rc = unlink(path);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline int
bfs_internal_rename(const char *oldpath, const char *newpath)
{
	int rc;
	do
		rc = rename(oldpath, newpath);
	while (rc < 0 && errno == EINTR);
	return rc;
}

static inline int
bfs_internal_lstat(const char *path, struct stat *st)
{
	int rc;
	do
		rc = lstat(path, st);
	while (rc < 0 && errno == EINTR);
	return rc;
}

/* mkstemp rewrites the template in place, so restore it before each retry. */
static inline int
bfs_internal_mkstemp(char *tmpl)
{
	char saved[BFS_PATH_MAX + 8];
	size_t len = strlen(tmpl) + 1;
	int fd;
	if (BFS_UNLIKELY(len > sizeof saved)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(saved, tmpl, len);
	do {
		memcpy(tmpl, saved, len);
		fd = mkstemp(tmpl);
	} while (fd < 0 && errno == EINTR);
	return fd;
}

/* Invariants shared by every handle operation: a live mapping keeps the path
 * that named it, covers exactly one counter, and owns an fd (readers too);
 * fd is owned only while mapped, so it is never below -1 (a zeroed handle may
 * still hold 0 until detach). Only the mapping's type is inspected, never its
 * contents: a truncated mapping must be detached, not read. */
static inline void
bfs_internal_assert_map(const bfs_internal_map *c)
{
	(void)c;
	BFS_ASSERT(c);
	BFS_ASSERT(c->fd >= -1);
	BFS_ASSERT(!c->m || c->fd >= 0);
	BFS_ASSERT(!c->m || c->path[0] != '\0');
}

static inline void
bfs_internal_detach(bfs_internal_map *c)
{
	bfs_internal_assert_map(c);
	/* fd is owned only while mapped, so a zeroed handle closes nothing */
	if (c->m) {
		munmap(c->m, BFS__COUNTER_SIZE);
		if (c->fd >= 0)
			close(c->fd);
	}
	c->m = NULL;
	c->fd = -1;
	c->dev = 0;
	c->ino = 0;
}

/* Returns 0 or -errno. */
static inline int
bfs_internal_attach(bfs_internal_map *c, bool writer)
{
	bfs_internal_assert_map(c);
	BFS_ASSERT(c->m == NULL);
	BFS_ASSERT(c->path[0] != '\0');
	int flags = (writer ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
	int fd = bfs_internal_open(c->path, flags);
	if (BFS_UNLIKELY(fd < 0))
		return -errno;
	struct stat st = {0};
	void *p = MAP_FAILED;
	int rc = 0;
	if (writer && BFS_UNLIKELY(bfs_internal_flock_ex_nb(fd) < 0))
		rc = errno == EWOULDBLOCK ? -EBUSY : -errno;
	else if (BFS_UNLIKELY(bfs_internal_fstat(fd, &st) < 0))
		rc = -errno;
	else if (BFS_UNLIKELY(!S_ISREG(st.st_mode) || st.st_size != BFS__COUNTER_SIZE))
		rc = -EPROTO;
	else if (BFS_UNLIKELY((p = bfs_internal_mmap(BFS__COUNTER_SIZE, writer ? PROT_READ | PROT_WRITE : PROT_READ, fd)) == MAP_FAILED))
		rc = -errno;
	else if (BFS_UNLIKELY(!bfs_internal_magic_ok(((bfs_internal_shm *)p)->magic,
	                                             writer)))
		rc = -EPROTO;
	if (BFS_UNLIKELY(rc)) {
		if (p != MAP_FAILED)
			munmap(p, BFS__COUNTER_SIZE);
		close(fd);
		return rc;
	}
	c->m = p;
	c->fd = fd; /* readers keep it too: it anchors the mapping's identity */
	c->dev = st.st_dev;
	c->ino = st.st_ino;
	BFS_ASSERT(c->m != NULL);
	BFS_ASSERT(c->fd >= 0);
	return 0;
}

/* One lstat, spent only after several unchanged reads: detach if the path no
 * longer names the mapped inode (replaced), vanished, or shrank. The common
 * path does no stat at all; identity comes from the dev/ino cached at attach,
 * since the fd pins the mapped inode and its number cannot be reused while we
 * hold it. Keeps the mapping on transient stat errors; the path is kept on
 * detach. A truncate that lands before this check can still fault (SIGBUS):
 * no handler is installed, so writers must never truncate. */
static inline void
bfs_internal_stale_check(bfs_internal_map *c)
{
	bfs_internal_assert_map(c);
	if (BFS_UNLIKELY(!c->m))
		return;
	struct stat st;
	if (BFS_UNLIKELY(bfs_internal_lstat(c->path, &st) < 0)) {
		int e = errno;
		if (e == ENOENT || e == ENOTDIR || e == ELOOP)
			bfs_internal_detach(c);
		return;
	}
	if (BFS_UNLIKELY(st.st_dev != c->dev || st.st_ino != c->ino ||
	                 st.st_size != BFS__COUNTER_SIZE))
		bfs_internal_detach(c);
}

/* Leaves the map safe to close even on failure. Refuses an open handle so a
 * mapping (and the writer's flock fd) is never leaked. */
/*@
  requires c != \null && \valid(c);
  requires path == \null || valid_string(path);
  requires path == \null ||
           \separated(c, path + (0 .. strlen(path)));
  assigns c->path[0 .. BFS_PATH_MAX - 1], c->fd;
  ensures \result == 0 || \result == -EINVAL ||
          \result == -ENAMETOOLONG || \result == -EBUSY;
  ensures \result == 0 ==> c->fd == -1;
  ensures \result == 0 ==> strlen(&c->path[0]) == strlen(path);
  ensures \result == 0 ==>
            \forall integer i; 0 <= i <= strlen(path) ==>
                c->path[i] == path[i];
  ensures \result != 0 ==> c->fd == \old(c->fd);
*/
static inline int
bfs_internal_init_map(bfs_internal_map *c, const char *path)
{
	BFS_ASSERT(c);
	if (BFS_UNLIKELY(!path || !*path))
		return -EINVAL;
	size_t len = strlen(path);
	if (BFS_UNLIKELY(len >= sizeof c->path))
		return -ENAMETOOLONG;
	if (BFS_UNLIKELY(c->m || c->path[0]))
		return -EBUSY;
	memcpy(c->path, path, len + 1);
	c->fd = -1;
	BFS_ASSERT(c->path[0] != '\0');
	BFS_ASSERT(strlen(c->path) < sizeof c->path);
	BFS_ASSERT(c->m == NULL);
	return 0;
}

static inline int
bfs_reader_open(bfs_reader_ty *r, const char *path)
{
	return r ? bfs_internal_init_map(&r->map, path) : -EINVAL;
}

static inline int
bfs_writer_open(bfs_writer_ty *w, const char *path)
{
	return w ? bfs_internal_init_map(&w->map, path) : -EINVAL;
}

static inline bool
bfs_read_weak_seq(bfs_reader_ty *r, int64_t *value, uint64_t *seq)
{
	if (BFS_UNLIKELY(!r || !value || !seq || !r->map.path[0])) {
		errno = EINVAL;
		return false;
	}
	int saved = errno;
	if (BFS_UNLIKELY(!r->map.m)) {
		r->last_seq = 0;
		r->same_reads = 0;
	} else if (BFS_UNLIKELY(r->same_reads >= BFS__STALE_TICKS)) {
		/* Several reads returned the same seq: the writer may be gone or
		 * the path may name a new file. One lstat decides; the common
		 * path never stats. */
		r->same_reads = 0;
		bfs_internal_stale_check(&r->map);
		if (!r->map.m)
			r->last_seq = 0;
	}
	if (BFS_UNLIKELY(!r->map.m)) {
		int rc = bfs_internal_attach(&r->map, false);
		if (BFS_UNLIKELY(rc)) {
			errno = -rc;
			return false;
		}
	}
	/* Restored only after attach succeeded: its retried open/mmap leave the
	 * last failure's errno (EINTR) behind even though they eventually won. */
	errno = saved;
	BFS_ASSERT(r->map.m != NULL);
	/* One acquire load: value and seq are one word, so the returned pair
	 * always comes from the same write and no retry loop is needed. The
	 * acquire orders the load against the writer's release store; the
	 * byte-order conversion wraps the whole word, never splits it. */
	uint64_t packed = bfs_internal_from_file(
	    atomic_load_explicit(&r->map.m->packed, memory_order_acquire));
	uint32_t s = bfs_internal_pack_seq(packed);
	/* Stale-path bookkeeping: a repeated seq counts up; any change (the
	 * version bump at a write start or the counter at a publish) resets
	 * the count, so a live writer never triggers the lstat. */
	if (s == r->last_seq)
		++r->same_reads;
	else
		r->same_reads = 0;
	r->last_seq = s;
	*value = (int64_t)bfs_internal_pack_value(packed);
	*seq = s;
	return true;
}

static inline bool
bfs_read_weak(bfs_reader_ty *r, int64_t *value)
{
	uint64_t seq;
	return bfs_read_weak_seq(r, value, &seq);
}

/* True for a legacy decimal text counter, e.g. "45000\n". */
static inline bool
bfs_internal_legacy_text(int fd, off_t size)
{
	char buf[BFS__LEGACY_MAX];
	ssize_t n;
	size_t i;
	size_t digits = 0;

	if (size <= 0 || size > (off_t)sizeof buf)
		return false;
	do
		n = read(fd, buf, sizeof buf);
	while (n < 0 && errno == EINTR);
	if (n != (ssize_t)size)
		return false;
	i = 0;
	if (buf[i] == '-' || buf[i] == '+')
		++i;
	for (; i < (size_t)n; ++i) {
		if (buf[i] >= '0' && buf[i] <= '9') {
			++digits;
			continue;
		}
		break;
	}
	if (!digits)
		return false;
	for (; i < (size_t)n; ++i)
		if (buf[i] != '\n' && buf[i] != '\r' && buf[i] != ' ' && buf[i] != '\t')
			return false;
	return true;
}

/* A stale file is recoverable only if it is empty or holds a legacy text
 * counter. Anything else may be the user's data, so it is left alone. On
 * success *fd_out holds the verified descriptor (the caller closes it); on
 * failure it is -1. */
static inline bool
bfs_internal_stale_recoverable(const char *path, int *fd_out)
{
	int fd = bfs_internal_open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	struct stat st;
	bool ok = false;

	*fd_out = -1;
	if (fd < 0)
		return false;
	if (bfs_internal_fstat(fd, &st) == 0 && S_ISREG(st.st_mode) &&
	    (st.st_size == 0 || bfs_internal_legacy_text(fd, st.st_size))) {
		ok = true;
		*fd_out = fd;
	}
	if (!ok)
		close(fd);
	return ok;
}

/* Remove a stale counter file so the writer can recreate it: an empty file or
 * a legacy text counter. Any other regular file is preserved and the original
 * -EPROTO is returned; anything that is not a regular file keeps failing with
 * -EPROTO. */
static inline int
bfs_internal_unlink_stale(const char *path)
{
	struct stat st;
	if (bfs_internal_lstat(path, &st) < 0)
		return -errno;
	if (!S_ISREG(st.st_mode))
		return -EPROTO;
	int fd = -1;
	if (!bfs_internal_stale_recoverable(path, &fd))
		return -EPROTO;
	/* The check above ran by name; a concurrent process may have replaced
	 * the path since. The fd pins the inode that was actually verified, so
	 * unlink only while the path still names that same inode. */
	struct stat by_fd;
	struct stat now;
	int rc = 0;
	if (BFS_UNLIKELY(bfs_internal_fstat(fd, &by_fd) < 0) ||
	    BFS_UNLIKELY(bfs_internal_lstat(path, &now) < 0) ||
	    BFS_UNLIKELY(now.st_dev != by_fd.st_dev || now.st_ino != by_fd.st_ino))
		rc = -EPROTO;
	else if (BFS_UNLIKELY(bfs_internal_unlink(path) < 0))
		rc = -errno;
	close(fd);
	return rc;
}

/* Fill a temporary file, fsync it, then publish it as path: link() when
 * creating (an existing path wins the race and is kept), rename() when
 * replacing (the V1 upgrade must not leave the path absent). The fsync
 * makes the contents durable before the name becomes visible, so a crash
 * cannot leave the path naming a partially written counter (which, unlike
 * an empty or legacy text file, is not recoverable). */
static inline int
bfs_internal_create_file(const char *path, uint32_t value, bool replace)
{
	BFS_ASSERT(path && path[0] != '\0');
	BFS_ASSERT(strlen(path) < BFS_PATH_MAX);
	char tmp[BFS_PATH_MAX + 8]; /* room for .XXXXXX */
	snprintf(tmp, sizeof tmp, "%s.XXXXXX", path);
	int fd = bfs_internal_mkstemp(tmp);
	if (BFS_UNLIKELY(fd < 0))
		return -errno;
	int rc = fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ? -errno : 0;
	bfs_internal_shm init = {
		.magic = bfs_internal_to_file(BFS__MAGIC_CURRENT),
		.packed = bfs_internal_to_file(bfs_internal_pack(0, value)),
	};
	ssize_t n = rc ? 0 : bfs_internal_write(fd, &init, sizeof init);
	if (!rc)
		rc = n < 0 ? -errno : n != sizeof init ? -ENOSPC
		                                      : 0;
	if (!rc && BFS_UNLIKELY(bfs_internal_fchmod(fd, bfs_internal_file_mode()) < 0))
		rc = -errno;
	if (!rc && BFS_UNLIKELY(bfs_internal_fsync(fd) < 0))
		rc = -errno;
	if (!rc && replace) {
		if (BFS_UNLIKELY(bfs_internal_rename(tmp, path) < 0))
			rc = -errno;
	} else if (!rc && BFS_UNLIKELY(bfs_internal_link(tmp, path) < 0 && errno != EEXIST)) {
		rc = -errno;
	}
	bfs_internal_unlink(tmp);
	close(fd);
	return rc;
}

/* The V1 on-disk layout, kept only to migrate a counter the current writer
 * attaches to: the packed struct above reinterprets the same 24 bytes. */
typedef struct {
	uint64_t magic;
	_Atomic int64_t value;
	_Atomic uint64_t seq;
} bfs_internal_shm_v1;

/* Upgrade an attached V1 seqlock counter to the packed format: recreate the
 * path as V2 (atomically, by rename) while holding the V1 file's lock, then
 * re-attach. The last V1 value is migrated, clamped to the 32-bit range. A
 * reader keeps its old mapping (writers never truncate) and notices the new
 * inode through the stale-path check. Returns 0 or -errno; on failure the
 * handle stays on the V1 mapping. */
static inline int
bfs_internal_upgrade_v1(bfs_internal_map *c)
{
	BFS_ASSERT(c->m != NULL);
	int64_t old = atomic_load_explicit(&((bfs_internal_shm_v1 *)c->m)->value,
	                                   memory_order_acquire);
	uint32_t keep = old < 0 ? 0
	                : old > (int64_t)UINT32_MAX ? (uint32_t)UINT32_MAX
	                                           : (uint32_t)old;
	struct stat st;
	/* The path may have been replaced while we waited for the lock. */
	if (BFS_UNLIKELY(bfs_internal_lstat(c->path, &st) < 0))
		return -errno;
	if (BFS_UNLIKELY(st.st_dev != c->dev || st.st_ino != c->ino))
		return -EPROTO;
	int rc = bfs_internal_create_file(c->path, keep, true);
	if (BFS_UNLIKELY(rc))
		return rc;
	bfs_internal_detach(c); /* releases the V1 lock */
	return bfs_internal_attach(c, true);
}

static inline int
bfs_write(bfs_writer_ty *w, int64_t value)
{
	if (BFS_UNLIKELY(!w || !w->map.path[0]))
		return -EINVAL;
	/* The packed word carries a 32-bit value (consumers use 0..999). */
	if (BFS_UNLIKELY(value < 0 || value > (int64_t)UINT32_MAX))
		return -ERANGE;
	int saved = errno;
	if (BFS_UNLIKELY(!w->map.m)) {
		int rc;
		int tries = 3;
		/* A creator that loses the race can find the winner's file gone
		 * again (unlinked, stale-recovered, or the winner died), so retry
		 * the create/attach sequence instead of returning -ENOENT. */
		do {
			rc = bfs_internal_attach(&w->map, true);
			if (rc == 0 && BFS_UNLIKELY(w->map.m->magic == BFS__MAGIC_V1))
				rc = bfs_internal_upgrade_v1(&w->map);
			if (rc == -ENOENT || rc == -EPROTO) {
				rc = rc == -EPROTO ? bfs_internal_unlink_stale(w->map.path) : 0;
				if (rc == -ENOENT)
					rc = 0; /* another writer removed it first */
				if (!rc)
					rc = bfs_internal_create_file(w->map.path,
					                              (uint32_t)value, false);
				if (!rc)
					rc = bfs_internal_attach(&w->map, true);
			}
		} while (rc == -ENOENT && --tries > 0);
		if (BFS_UNLIKELY(rc))
			return rc;
	}
	BFS_ASSERT(w->map.m != NULL);
	/* Open a new write epoch: bump the 8-bit version inside its field.
	 * Only one writer exists (flock), so this read-modify-write cannot race
	 * another writer. A reader may observe the bumped word; it still pairs
	 * the last published value with its counter, so no pair is ever torn. */
	uint64_t p = bfs_internal_from_file(
	    atomic_load_explicit(&w->map.m->packed, memory_order_relaxed));
	uint32_t s = bfs_internal_seq_version_next(bfs_internal_pack_seq(p));
	atomic_store_explicit(&w->map.m->packed,
	                      bfs_internal_to_file(
	                          bfs_internal_pack(s, bfs_internal_pack_value(p))),
	                      memory_order_relaxed);
	/* Publish value and counter with one release store: a reader that
	 * observes it observes both. The counter wraps inside its 24-bit field,
	 * keeping the version. */
	s = bfs_internal_seq_next(s);
	atomic_store_explicit(&w->map.m->packed,
	                      bfs_internal_to_file(bfs_internal_pack(s, (uint32_t)value)),
	                      memory_order_release);
	BFS_ASSERT(bfs_internal_pack_value(bfs_internal_from_file(
	               atomic_load_explicit(&w->map.m->packed, memory_order_relaxed))) ==
	           (uint32_t)value);
	errno = saved;
	return 0;
}

static inline void
bfs_reader_close(bfs_reader_ty *r)
{
	if (r) {
		bfs_internal_detach(&r->map);
		r->map.path[0] = '\0';
		BFS_ASSERT(r->map.m == NULL);
		BFS_ASSERT(r->map.fd == -1);
		BFS_ASSERT(r->map.path[0] == '\0');
	}
}

static inline void
bfs_writer_close(bfs_writer_ty *w)
{
	if (w) {
		bfs_internal_detach(&w->map);
		w->map.path[0] = '\0';
		BFS_ASSERT(w->map.m == NULL);
		BFS_ASSERT(w->map.fd == -1);
		BFS_ASSERT(w->map.path[0] == '\0');
	}
}

#endif

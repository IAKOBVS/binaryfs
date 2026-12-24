/* Frama-C Eva harness for bfs_internal_legacy_text (binaryfs.h).
 *
 * Not part of the build or the default test run. Run from the binaryfs repo
 * root:
 *
 *   frama-c -eva -cpp-extra-args="-I." proofs/frama-c/legacy_text_harness.c
 *
 * Drives the legacy text-counter recogniser with an arbitrary fd and size.
 * read(2) is modeled at its C contract by a harness stub: it initializes the
 * buffer it is given and returns a value in -1 .. count (Eva's builtin model
 * leaves the destination uninitialized, which raises uninitialized-read
 * alarms on buf[i] that say nothing about binaryfs). Goal: no runtime error -
 * out-of-bounds read on the on-stack buf, or overflow in the index/digit
 * arithmetic - for any input.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __FRAMAC__
#	include "__fc_builtin.h"
#endif
#include "frama_c_stubs.h"

static ssize_t
harness_read(int fd, void *buf, size_t count)
{
	(void)fd;
	Frama_C_make_unknown(buf, count);
	return (ssize_t)Frama_C_interval(-1, (int)count);
}
#define read harness_read

#include "binaryfs.h"

int main(void)
{
	int fd = Frama_C_interval(-1, 64);
	off_t size = Frama_C_interval(-64, 64);
	bool ok = bfs_internal_legacy_text(fd, size);
	/* A recognised counter fits the on-stack buffer. Eva does not refine by
	 * the return value, so this stays unknown there (harness-limited). */
	/*@ assert ok == \false || (size > 0 && size <= BFS__LEGACY_MAX); */
	return ok ? 0 : 1;
}

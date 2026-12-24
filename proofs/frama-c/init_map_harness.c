/* Frama-C harness for bfs_internal_init_map (binaryfs.h).
 *
 * Not part of the build or the default test run. Run from the binaryfs repo
 * root:
 *
 *   frama-c -eva -cpp-extra-args="-I." proofs/frama-c/init_map_harness.c
 *
 *   frama-c -wp -wp-rte -wp-fct bfs_internal_init_map \
 *           -wp-prover z3,alt-ergo -wp-timeout 90 \
 *           -cpp-extra-args="-I." proofs/frama-c/init_map_harness.c
 *
 * main() is the Eva entry point: it drives the API with nondeterministic
 * path and handle states. The ACSL contract of bfs_internal_init_map lives
 * in binaryfs.h; WP proves it on the function itself.
 */
#include "binaryfs.h"
#ifdef __FRAMAC__
#	include "__fc_builtin.h"
#endif
#include "frama_c_stubs.h"

/* Fills buf with any NUL-terminated string of length 0 .. size-1. */
static void
any_string(char *buf, size_t size)
{
	Frama_C_make_unknown(buf, size - 1);
	buf[size - 1] = '\0';
}

static bfs_internal_shm attached;

/* Any handle state: attached or not, any fd, any first path byte. The rest of
 * path is left uninitialized: init_map only reads path[0] and writes the copy. */
static void
any_map(bfs_internal_map *c)
{
	c->m = Frama_C_interval(0, 1) ? &attached : NULL;
	c->fd = Frama_C_interval(-1, 64);
	c->path[0] = (char)Frama_C_interval(0, 255);
}

int main(void)
{
	bfs_reader_ty r;
	bfs_writer_ty w;
	char path[BFS_PATH_MAX + 1];
	int rc;

	any_map(&r.map);
	any_map(&w.map);
	any_string(path, sizeof path);

	rc = bfs_reader_open(&r, path);
	if (rc == 0) {
		/*@ assert r.map.fd == -1; */
		/*@ assert r.map.path[0] != '\0'; */
		/* An open handle is refused before the path is copied. */
		int rc2 = bfs_internal_init_map(&r.map, path);
		/*@ assert rc2 == -EBUSY || rc2 == -EINVAL ||
		           rc2 == -ENAMETOOLONG; */
	}
	rc = bfs_writer_open(&w, path);
	if (rc == 0)
		/*@ assert w.map.fd == -1; */

	/* Documented argument errors stay error handling, not assertions. */
	rc = bfs_reader_open(NULL, path);
	/*@ assert rc == -EINVAL; */
	rc = bfs_writer_open(&w, NULL);
	/* returns -EINVAL, or -EBUSY first if w was already open */
	/*@ assert rc == -EINVAL || rc == -EBUSY || rc == -ENAMETOOLONG; */
	rc = bfs_writer_open(&w, "");
	/*@ assert rc == -EINVAL || rc == -EBUSY; */
	return 0;
}

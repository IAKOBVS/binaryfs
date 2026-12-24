/* Frama-C builtin declarations for clangd/LSP (not definitions). */
#ifndef BINARYFS_PROOFS_FRAMAC_FRAMA_C_STUBS_H
#define BINARYFS_PROOFS_FRAMAC_FRAMA_C_STUBS_H

#ifndef __FRAMAC__
#include <stddef.h>

extern void Frama_C_make_unknown(char *p, size_t l);
extern int Frama_C_interval(int min, int max);
#endif

#endif

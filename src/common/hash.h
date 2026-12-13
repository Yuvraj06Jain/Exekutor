// SHA-1 used to identify programs by content. Output is 40 hex chars + '\0', same as sha1sum.

#ifndef COMMON_HASH_H
#define COMMON_HASH_H

#include <stddef.h>
#include "common/types.h"

void sha1_buffer(void *data, size_t len, char *out);

// returns 0, or -1 if the file can't be read (out is then "")
int sha1_file(char *path, char *out);

#endif

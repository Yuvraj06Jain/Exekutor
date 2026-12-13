#ifndef COMMON_FILEUTIL_H
#define COMMON_FILEUTIL_H

#include <stdint.h>
#include <sys/types.h>

// reads the whole file into a malloc()'d buffer (caller frees), fails if bigger than max_size
int file_read_all(char *path, uint32_t max_size, char **data, uint32_t *size);

// writes to "<path>.tmp" then renames it over path, so path is never half written
int file_write_atomic(char *path, void *data, uint32_t size, mode_t mode);

// "./tests/hello" -> "hello", points into path
char *path_base_name(char *path);

#endif

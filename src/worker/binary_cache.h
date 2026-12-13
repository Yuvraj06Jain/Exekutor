#ifndef WORKER_BINARY_CACHE_H
#define WORKER_BINARY_CACHE_H

#include <stddef.h>
#include <stdint.h>

#define BCACHE_PATH_MAX 1100

//reads OSN_CACHE_DIR and OSN_CACHE_SIZE_MB and creates the folder, -1 if it can't be used
int bcache_init(void);

//absolute path of the cached copy of a prog, <cache dir>/<name>_<hash>
void bcache_path(char *program, char *hash, char *out, size_t n);

int bcache_exists(char *path);

//marks the file as just used so oldest used order survives restarts
void bcache_touch(char *path);

//checks and stores a MSG_BINARY_DATA payload,then evicts old progs while over the limit
//in_use(hash) says if a job still needs a file, *evicted=progs removed
int bcache_store(char *tag, uint32_t len, void *payload, int (*in_use)(char *hash), int *evicted);

//sends full list of cached progs
int bcache_send_inventory(int sock, char *tag);

#endif

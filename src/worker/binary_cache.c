#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "common/fileutil.h"
#include "common/hash.h"
#include "common/log.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/types.h"
#include "worker/binary_cache.h"

#define MAX_CACHED_FILES 1024

typedef struct{
    char path[BCACHE_PATH_MAX];
    char hash[HASH_STR_LEN];
    uint64_t size;
    struct timespec used;
}CachedFile;

static char cache_dir[BCACHE_PATH_MAX];
static uint64_t limit_bytes;
static CachedFile files[MAX_CACHED_FILES];

//mkdir -p
static int make_dirs(char *path){
    char tmp[BCACHE_PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
    for(char *p = tmp + 1; *p; p++){
        if(*p != '/') continue;
        *p = '\0';
        if(mkdir(tmp, 0755) < 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if(mkdir(tmp, 0755) < 0 && errno != EEXIST) return -1;
    return 0;
}

int bcache_init(void){
    char *dir = getenv(CACHE_DIR_ENV);
    if(dir == NULL || dir[0] == '\0') dir = DEFAULT_CACHE_DIR;

    long mb = DEFAULT_CACHE_SIZE_MB;
    char *text = getenv(CACHE_SIZE_ENV);
    if(text != NULL && text[0] != '\0'){
        char *end;
        long v = strtol(text, &end, 10);
        if(*end == '\0' && v > 0) mb = v;
        else log_line("WORKER", "Warning: %s='%s' is not a positive number, using %dMB.", CACHE_SIZE_ENV, text, DEFAULT_CACHE_SIZE_MB);
    }
    limit_bytes = (uint64_t)mb * 1024 * 1024;

    if(make_dirs(dir) < 0 || realpath(dir, cache_dir) == NULL){
        log_line("WORKER", "Error: cannot use cache folder '%s': %s", dir, strerror(errno));
        return -1;
    }
    log_line("WORKER", "Program cache: %s (limit %ldMB)", cache_dir, mb);
    return 0;
}

void bcache_path(char *program, char *hash, char *out, size_t n){
    snprintf(out, n, "%s/%s_%s", cache_dir, path_base_name(program), hash);
}

int bcache_exists(char *path){
    return access(path, R_OK) == 0;
}

void bcache_touch(char *path){
    struct timespec ts[2];
    clock_gettime(CLOCK_REALTIME, &ts[0]);
    ts[1] = ts[0];
    utimensat(AT_FDCWD, path, ts, 0);
}

//40 hex chars after the last '_' of a cache file name
static char *hash_in_name(char *name){
    size_t len = strlen(name);
    if(len < HASH_STR_LEN + 1 || name[len - HASH_STR_LEN] != '_') return NULL;
    char *h = name + len - (HASH_STR_LEN - 1);
    for(int i = 0; i < HASH_STR_LEN - 1; i++)
        if(!((h[i] >= '0' && h[i] <= '9') || (h[i] >= 'a' && h[i] <= 'f'))) return NULL;
    return h;
}

//lists the progs in the cache folder and rets how many
static int scan_cache(void){
    DIR *d = opendir(cache_dir);
    if(d == NULL) return 0;

    int n = 0;
    struct dirent *e;
    while((e = readdir(d)) != NULL && n < MAX_CACHED_FILES){
        char *h = hash_in_name(e->d_name);
        if(h == NULL) continue;

        CachedFile *f = &files[n];
        if(snprintf(f->path, sizeof f->path, "%s/%s", cache_dir, e->d_name) >= (int)sizeof f->path) continue;
        struct stat st;
        if(stat(f->path, &st) < 0 || !S_ISREG(st.st_mode)) continue;

        snprintf(f->hash, sizeof f->hash, "%s", h);
        f->size = (uint64_t)st.st_size;
        f->used = st.st_mtim;
        n++;
    }
    closedir(d);
    return n;
}

static int older(CachedFile *a, CachedFile *b){
    if(a->used.tv_sec != b->used.tv_sec) return a->used.tv_sec < b->used.tv_sec;
    return a->used.tv_nsec < b->used.tv_nsec;
}

//removes least recently used progs until the folder fits, not the file just stored or one in use
static int evict_old(char *tag, char *keep, int (*in_use)(char *hash)){
    int evicted = 0;
    for(;;){
        int n = scan_cache();
        uint64_t total = 0;
        for(int i = 0; i < n; i++) total += files[i].size;
        if(total <= limit_bytes) break;

        int victim = -1;
        for(int i = 0; i < n; i++){
            if(strcmp(files[i].path, keep) == 0) continue;
            if(in_use != NULL && in_use(files[i].hash)) continue;
            if(victim < 0 || older(&files[i], &files[victim])) victim = i;
        }
        if(victim < 0){
            log_line(tag, "Cache is over its limit but nothing can be evicted right now.");
            break;
        }

        log_line(tag, "Cache over limit (%llu KB of %llu KB): evicting %s", (unsigned long long)(total / 1024), (unsigned long long)(limit_bytes / 1024), path_base_name(files[victim].path));
        if(unlink(files[victim].path) < 0) break;
        evicted++;
    }
    return evicted;
}

int bcache_store(char *tag, uint32_t len, void *payload, int (*in_use)(char *hash), int *evicted){
    *evicted = 0;
    if(len < sizeof(BinaryDataMsg)){
        log_line(tag, "Ignoring a program transfer that is too short.");
        return -1;
    }

    BinaryDataMsg *b = payload;
    b->hash[sizeof b->hash - 1] = '\0';
    b->name[sizeof b->name - 1] = '\0';
    if((uint64_t)len != (uint64_t)sizeof(BinaryDataMsg) + b->size){
        log_line(tag, "Job %u: program transfer has the wrong length, ignoring it.", b->job_id);
        return -1;
    }

    char *data = (char *)payload + sizeof(BinaryDataMsg);
    char actual[HASH_STR_LEN];
    sha1_buffer(data, b->size, actual);
    if(strcmp(actual, b->hash) != 0){
        log_line(tag, "Job %u: program %s arrived damaged (sha1 mismatch), not storing it.", b->job_id, b->name);
        return -1;
    }

    char *base = path_base_name(b->name);
    if(base[0] == '\0' || strcmp(base, ".") == 0 || strcmp(base, "..") == 0){
        log_line(tag, "Job %u: bad program name in transfer.", b->job_id);
        return -1;
    }

    char path[BCACHE_PATH_MAX];
    bcache_path(base, b->hash, path, sizeof path);
    if(file_write_atomic(path, data, b->size, 0755) < 0){
        log_line(tag, "Job %u: cannot store %s in the cache: %s", b->job_id, base, strerror(errno));
        return -1;
    }
    bcache_touch(path);
    log_line(tag, "Job %u: stored %s in the cache (%u bytes, sha1 %.4s...)", b->job_id, base, b->size, b->hash);

    *evicted = evict_old(tag, path, in_use);
    return 0;
}

int bcache_send_inventory(int sock, char *tag){
    CacheEntry list[MAX_WORKER_CACHE];
    int n = scan_cache();
    int count = 0;
    for(int i = 0; i < n && count < MAX_WORKER_CACHE; i++){
        memset(&list[count], 0, sizeof list[count]);
        snprintf(list[count].hash, sizeof list[count].hash, "%s", files[i].hash);
        count++;
    }
    log_line(tag, "Sending cache inventory: %d program(s).", count);
    return send_msg(sock, MSG_CACHE_INVENTORY, count ? list : NULL, (uint32_t)(count * sizeof(CacheEntry)));
}

// Executable caching, scheduler side (scheduler only). Implemented in scheduler/cache.c.

#ifndef COMMON_CACHE_H
#define COMMON_CACHE_H

#include <stdint.h>
#include "common/protocol.h"
#include "scheduler/state.h"

// fills j->hash ("" for PATH commands or unreadable files). Without cluster_lock
void cache_hash_job(Job *j);

// 1 if worker w should already have this program. cluster_lock held
int cache_worker_has(Worker *w, char *hash);

// before MSG_JOB_ASSIGN: sends MSG_BINARY_DATA if needed, may clear ASSIGN_CACHED_BINARY
// hashes the bytes it sends and updates a->hash, so a file edited after submit isn't cached under the old hash
// returns -1 if the send failed. Without cluster_lock; a big file blocks the caller (passes run at least once per second, 4A)
int cache_send_binary(WorkerEntry *we, JobAssignMsg *a);

// MSG_CACHE_INVENTORY: replaces the worker's list. Without cluster_lock
void cache_on_inventory(WorkerEntry *we, void *payload, uint32_t len);

// MSG_CACHE_MISS: forget the hash and resend the file (the worker kept the assignment), not a failed attempt. Without cluster_lock
void cache_on_miss(WorkerEntry *we, CacheMissMsg *m);

#endif

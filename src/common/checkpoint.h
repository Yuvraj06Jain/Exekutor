// Checkpoints (Section 14), used by the worker and the scheduler.

#ifndef COMMON_CHECKPOINT_H
#define COMMON_CHECKPOINT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include "common/protocol.h"

// worker side

typedef struct{
    int seen;
    dev_t dev;
    ino_t ino;
    off_t size;
    time_t sec;
    long nsec;
}CheckpointWatch;

// "<job_dir>/checkpoint"
void checkpoint_dir_path(char *job_dir, char *out, size_t n);

// creates dir with data as its state file (none if size is 0), given to nobody when root. In the child, before dropping privileges
int checkpoint_setup_dir(char *dir, void *data, uint32_t size);

// remembers the state file as it is now, so a restored checkpoint isn't sent back
void checkpoint_watch_init(char *dir, CheckpointWatch *w);

// 1 = new checkpoint in *data (malloc'd, caller frees), 0 = nothing new, -1 = changed but unreadable or too big
int checkpoint_poll(char *dir, CheckpointWatch *w, char **data, uint32_t *size);

// both sides

// malloc'd CheckpointMsg + bytes, *len = total length
void *checkpoint_msg_build(uint32_t job_id, uint32_t seq, void *data, uint32_t size, uint32_t *len);

// checks a received payload, *data points into it. 0 ok, -1 malformed
int checkpoint_msg_parse(void *payload, uint32_t len, CheckpointMsg **m, char **data);

// scheduler side, cluster_lock held

// keeps a copy as the job's latest checkpoint and numbers it
int checkpoint_store(Job *j, void *data, uint32_t size);

// MSG_CHECKPOINT_RESTORE payload for j, NULL if it has none
void *checkpoint_restore_msg(Job *j, uint32_t *len);

// frees the bytes once the job has ended, number/size/time stay for status
void checkpoint_release(Job *j);

// "#5, 120 bytes, 3s old" or "none"
void checkpoint_describe(Job *j, time_t now, char *buf, size_t n);

#endif

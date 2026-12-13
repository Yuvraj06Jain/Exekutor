#ifndef SCHEDULER_STATE_H
#define SCHEDULER_STATE_H

#include <pthread.h>
#include "common/types.h"

// Guards both tables; held only for in-memory work, never during socket I/O, so status/nodes never wait on the network
extern pthread_mutex_t cluster_lock;

// send_lock serialises writes to the worker's socket; info.fd is only used/closed under it so a closed fd is never reused mid-write
typedef struct WorkerEntry{
    Worker info;
    pthread_mutex_t send_lock;
    long long last_heartbeat_ms;    // monotonic clock, used by the heartbeat timer
    struct WorkerEntry *next;
}WorkerEntry;

extern WorkerEntry *worker_list;
extern Job *job_list;

WorkerEntry *state_add_worker(int fd, char *ip, uint32_t cores, uint32_t ram_mb, uint32_t gpus);

Job *state_new_job(JobSpec *spec, char *user, int is_path_command);

// Id is given only after the queue accepts the job, so a QUEUE_FULL submit doesn't use up an id
void state_add_job(Job *j);

Job *state_find_job(uint32_t id);

// Milliseconds on a clock that never jumps back (for timeouts)
long long state_now_ms(void);

// Call with cluster_lock held
WorkerEntry *state_find_worker(uint32_t id);

// Gives the job's cores, RAM and GPUs back to its worker; call with cluster_lock held, once per finished job
void state_release_job(Job *j);

// Call without cluster_lock held (may block on the network)
int worker_send(WorkerEntry *we, uint32_t type, void *payload, uint32_t len);

void worker_close_conn(WorkerEntry *we);

#endif

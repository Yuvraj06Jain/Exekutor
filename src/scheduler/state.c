#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "common/log.h"
#include "common/net.h"
#include "scheduler/state.h"

pthread_mutex_t cluster_lock = PTHREAD_MUTEX_INITIALIZER;
WorkerEntry *worker_list = NULL;
Job *job_list = NULL;

// ASSUMPTION: worker ids start at 1001 and job ids at 1, as in the spec's examples
static uint32_t next_worker_id = 1001;
static uint32_t next_job_id = 1;

static void *xcalloc(size_t n){
    void *p = calloc(1, n);
    if(!p){
        log_line("SCHEDULER", "Out of memory.");
        exit(1);
    }
    return p;
}

WorkerEntry *state_add_worker(int fd, char *ip, uint32_t cores, uint32_t ram_mb, uint32_t gpus){
    WorkerEntry *we = xcalloc(sizeof *we);
    we->info.id = next_worker_id++;
    we->info.fd = fd;
    we->info.state = ALIVE;
    we->info.cores_total = we->info.cores_free = cores;
    we->info.ram_total_mb = we->info.ram_free_mb = ram_mb;
    we->info.gpus_total = we->info.gpus_free = gpus;
    we->info.running_jobs = 0;
    we->info.last_heartbeat = time(NULL);
    we->last_heartbeat_ms = state_now_ms();
    strncpy(we->info.ip, ip, sizeof we->info.ip - 1);
    pthread_mutex_init(&we->send_lock, NULL);

    WorkerEntry **pp = &worker_list;
    while(*pp)
        pp = &(*pp)->next;
    *pp = we;
    return we;
}

Job *state_new_job(JobSpec *spec, char *user, int is_path_command){
    Job *j = xcalloc(sizeof *j);
    j->spec = *spec;
    strncpy(j->user, user, MAX_USERNAME);
    j->state = QUEUED;
    j->worker_id = 0;
    j->binary_is_path_command = is_path_command;
    j->submit_time = j->queued_since = time(NULL);
    return j;
}

void state_add_job(Job *j){
    j->id = next_job_id++;
    j->next = job_list;
    job_list = j;
}

Job *state_find_job(uint32_t id){
    for(Job *j = job_list; j; j = j->next)
        if(j->id == id)
            return j;
    return NULL;
}

long long state_now_ms(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

WorkerEntry *state_find_worker(uint32_t id){
    for(WorkerEntry *we = worker_list; we != NULL; we = we->next){
        if(we->info.id == id){
            return we;
        }
    }
    return NULL;
}

void state_release_job(Job *j){
    WorkerEntry *we = state_find_worker(j->worker_id);
    if(we == NULL){
        return;
    }
    Worker *w = &we->info;
    w->cores_free += j->spec.cores;
    w->ram_free_mb += j->spec.ram_mb;
    w->gpus_free += j->spec.gpus;
    if(w->running_jobs > 0){
        w->running_jobs--;
    }
}

int worker_send(WorkerEntry *we, uint32_t type, void *payload, uint32_t len){
    pthread_mutex_lock(&we->send_lock);
    int rc = -1;
    if(we->info.fd >= 0){
        rc = send_msg(we->info.fd, type, payload, len);
        // a half-sent message breaks the stream, so end the session; its reader thread does the cleanup
        if(rc < 0){
            shutdown(we->info.fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&we->send_lock);
    return rc;
}

void worker_close_conn(WorkerEntry *we){
    pthread_mutex_lock(&we->send_lock);
    if(we->info.fd >= 0){
        close(we->info.fd);
        we->info.fd = -1;
    }
    pthread_mutex_unlock(&we->send_lock);
}

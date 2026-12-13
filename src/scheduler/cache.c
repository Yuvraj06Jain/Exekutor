#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/cache.h"
#include "common/fileutil.h"
#include "common/hash.h"
#include "common/log.h"
#include "scheduler/events.h"
#include "scheduler/jobend.h"
#include "scheduler/logs.h"
#include "scheduler/sched.h"
#include "scheduler/state.h"

//biggest program sent,leave room for BinaryDataMsg header
#define MAX_BINARY_SIZE (MAX_PAYLOAD - (uint32_t)sizeof(BinaryDataMsg))

void cache_hash_job(Job *j){
    j->hash[0] = '\0';
    if(j->binary_is_path_command) return;
    if(sha1_file(j->spec.binary, j->hash) < 0) j->hash[0] = '\0';
}

int cache_worker_has(Worker *w, char *hash){
    if(hash[0] == '\0') return 0;
    for(uint32_t i = 0; i < w->cached_count; i++)
        if(strcmp(w->cached[i], hash) == 0) return 1;
    return 0;
}

//call with cluster_lock held
static void remember(Worker *w, char *hash){
    if(cache_worker_has(w, hash)) return;
    if(w->cached_count == MAX_WORKER_CACHE){        //if list full forget the oldest entry
        memmove(w->cached[0], w->cached[1], (MAX_WORKER_CACHE - 1) * HASH_STR_LEN);
        w->cached_count--;
    }
    snprintf(w->cached[w->cached_count++], HASH_STR_LEN, "%s", hash);
}

//call with cluster_lock held
static void forget(Worker *w, char *hash){
    for(uint32_t i = 0; i < w->cached_count; i++){
        if(strcmp(w->cached[i], hash) != 0) continue;
        memmove(w->cached[i], w->cached[i + 1], (w->cached_count - i - 1) * HASH_STR_LEN);
        w->cached_count--;
        return;
    }
}

//reads the prog and sends it as MSG_BINARY_DATA, hash gets the hash of the bytes actually sent
static int send_file(WorkerEntry *we, uint32_t job_id, char *path, char *hash, uint32_t *size_out){
    char *data;
    uint32_t size;
    if(file_read_all(path, MAX_BINARY_SIZE, &data, &size) < 0) return -2;

    BinaryDataMsg *m = malloc(sizeof *m + size);
    if(m == NULL){
        free(data);
        return -1;
    }
    memset(m, 0, sizeof *m);
    m->job_id = job_id;
    m->size = size;
    sha1_buffer(data, size, m->hash);
    snprintf(m->name, sizeof m->name, "%s", path_base_name(path));
    memcpy((char *)m + sizeof *m, data, size);
    free(data);

    snprintf(hash, HASH_STR_LEN, "%s", m->hash);
    *size_out = size;
    int rc = worker_send(we, MSG_BINARY_DATA, m, (uint32_t)(sizeof *m + size));
    free(m);
    return rc;
}

int cache_send_binary(WorkerEntry *we, JobAssignMsg *a){
    if(!(a->flags & ASSIGN_CACHED_BINARY)) return 0;

    pthread_mutex_lock(&cluster_lock);
    uint32_t wid = we->info.id;
    int has = cache_worker_has(&we->info, a->hash);
    pthread_mutex_unlock(&cluster_lock);

    if(has){
        log_line("SCHEDULER", "Job %u: %s already cached (sha1 %.4s...) on Worker %u, not sending", a->job_id, a->name, a->hash, wid);
        return 0;
    }

    char hash[HASH_STR_LEN];
    uint32_t size = 0;
    int rc = send_file(we, a->job_id, a->name, hash, &size);
    if(rc == -2){
        log_line("SCHEDULER", "Job %u: cannot read %s any more, Worker %u will run it by path", a->job_id, a->name, wid);
        a->flags &= ~ASSIGN_CACHED_BINARY;
        a->hash[0] = '\0';
        return 0;
    }
    if(rc < 0) return -1;

    //file may have changed since job was submitted so worker caches what we really sent
    snprintf(a->hash, sizeof a->hash, "%s", hash);

    pthread_mutex_lock(&cluster_lock);
    remember(&we->info, hash);
    pthread_mutex_unlock(&cluster_lock);

    log_line("SCHEDULER", "Job %u: sent %s (%u bytes, sha1 %.4s...) -> Worker %u", a->job_id, a->name, size, hash, wid);
    return 0;
}

void cache_on_inventory(WorkerEntry *we, void *payload, uint32_t len){
    uint32_t n = len / (uint32_t)sizeof(CacheEntry);
    if(n > MAX_WORKER_CACHE) n = MAX_WORKER_CACHE;
    CacheEntry *list = payload;

    pthread_mutex_lock(&cluster_lock);
    Worker *w = &we->info;
    w->cached_count = 0;
    for(uint32_t i = 0; i < n; i++){
        list[i].hash[sizeof list[i].hash - 1] = '\0';
        snprintf(w->cached[w->cached_count++], HASH_STR_LEN, "%s", list[i].hash);
    }
    uint32_t wid = w->id;
    pthread_mutex_unlock(&cluster_lock);

    log_line("SCHEDULER", "Worker %u cache inventory: %u program(s)", wid, n);
}

//no copy on either side so the job can never start, fail it and free the worker's waiting slot
static void fail_unreadable(WorkerEntry *we, uint32_t job_id, char *path){
    char owner[MAX_USERNAME + 1] = "";
    char reason[MAX_REASON];
    snprintf(reason, sizeof reason, "Program %s can no longer be read by the scheduler", path_base_name(path));
    JobEndWork done = JOB_END_WORK_INIT;

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(job_id);
    int ours = j != NULL && j->state == RUNNING && j->worker_id == we->info.id;
    if(ours){
        state_release_job(j);
        j->state = FAILED;
        j->end_time = time(NULL);
        snprintf(j->reason, sizeof j->reason, "%s", reason);
        snprintf(owner, sizeof owner, "%s", j->user);
        jobend_note(j, &done);
    }
    pthread_mutex_unlock(&cluster_lock);

    JobCancelMsg c = { job_id };
    worker_send(we, MSG_JOB_CANCEL, &c, sizeof c);
    if(!ours) return;

    log_line("SCHEDULER", "Job %u RUNNING -> FAILED (%s)", job_id, reason);
    event_to_user(owner, "Job %u FAILED. Reason: %s.", job_id, reason);
    logs_job_ended(job_id, FAILED);
    jobend_flush(&done);
    sched_trigger();
}

void cache_on_miss(WorkerEntry *we, CacheMissMsg *m){
    m->hash[sizeof m->hash - 1] = '\0';
    char path[MAX_PATH_LEN];
    path[0] = '\0';

    pthread_mutex_lock(&cluster_lock);
    uint32_t wid = we->info.id;
    forget(&we->info, m->hash);
    Job *j = state_find_job(m->job_id);
    if(j != NULL) snprintf(path, sizeof path, "%s", j->spec.binary);
    pthread_mutex_unlock(&cluster_lock);

    char hash[HASH_STR_LEN];
    uint32_t size = 0;
    int rc = path[0] ? send_file(we, m->job_id, path, hash, &size) : -2;
    if(rc == -2){
        log_line("SCHEDULER", "Job %u: Worker %u lost its copy and %s cannot be read", m->job_id, wid, path[0] ? path : "the program");
        fail_unreadable(we, m->job_id, path);
        return;
    }
    if(rc < 0){
        log_line("SCHEDULER", "Job %u: could not re-send the program to Worker %u", m->job_id, wid);
        return;
    }

    pthread_mutex_lock(&cluster_lock);
    remember(&we->info, hash);
    pthread_mutex_unlock(&cluster_lock);
    log_line("SCHEDULER", "Job %u: Worker %u missed its cached copy, re-sent %s (%u bytes, sha1 %.4s...)", m->job_id, wid, path, size, hash);
}

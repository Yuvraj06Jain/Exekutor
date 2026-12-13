#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/deps.h"
#include "common/log.h"
#include "scheduler/events.h"
#include "scheduler/queue.h"
#include "scheduler/state.h"

static int ended_badly(JobState s){
    return s == FAILED || s == FAILED_PERMANENT || s == CANCELLED;
}

static int cmp_u32(const void *a, const void *b){
    uint32_t x = *(const uint32_t *)a;
    uint32_t y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

// Appends an id to a growing array, -1 if out of memory
static int ids_add(uint32_t **ids, uint32_t *count, uint32_t *cap, uint32_t id){
    if(*count == *cap){
        uint32_t new_cap = (*cap == 0) ? 16 : *cap * 2;
        uint32_t *bigger = realloc(*ids, sizeof(uint32_t) * new_cap);
        if(bigger == NULL){
            return -1;
        }
        *ids = bigger;
        *cap = new_cap;
    }
    (*ids)[(*count)++] = id;
    return 0;
}

// Same for the list the caller gets back
static void cancelled_add(JobIdList *l, uint32_t id){
    if(l == NULL){
        return;
    }
    if(l->count == l->cap){
        int new_cap = (l->cap == 0) ? 8 : l->cap * 2;
        uint32_t *bigger = realloc(l->ids, sizeof(uint32_t) * (size_t)new_cap);
        if(bigger == NULL){
            log_line("SCHEDULER", "Out of memory; log followers of Job %u will not be told it ended.", id);
            return;
        }
        l->ids = bigger;
        l->cap = new_cap;
    }
    l->ids[l->count++] = id;
}

int deps_resolve(Job *j, char *err, size_t n){
    free(j->dep_ids);
    j->dep_ids = NULL;
    j->dep_ids_count = 0;

    if(j->spec.dep_count > MAX_DEPENDS){
        snprintf(err, n, "Too many dependencies (at most %d entries).", MAX_DEPENDS);
        return DEPS_ERROR;
    }

    uint32_t *ids = NULL;
    uint32_t count = 0;
    uint32_t cap = 0;
    int oom = 0;

    for(uint32_t i = 0; i < j->spec.dep_count && !oom; i++){
        DepRef *d = &j->spec.deps[i];

        if(!d->is_group){
            if(d->id == 0 || state_find_job(d->id) == NULL){
                snprintf(err, n, "Job %u does not exist.", d->id);
                free(ids);
                return DEPS_ERROR;
            }
            oom = (ids_add(&ids, &count, &cap, d->id) < 0);
            continue;
        }

        //every job that is in group N right now, jobs that join later dont count
        int members = 0;
        for(Job *o = job_list; o != NULL && !oom; o = o->next){
            if(d->id != 0 && o->spec.group_id == d->id){
                members++;
                oom = (ids_add(&ids, &count, &cap, o->id) < 0);
            }
        }
        if(members == 0 && !oom){
            snprintf(err, n, "Group %u does not exist (no job is in it).", d->id);
            free(ids);
            return DEPS_ERROR;
        }
    }
    if(oom){
        snprintf(err, n, "Out of memory.");
        free(ids);
        return DEPS_ERROR;
    }

    // ascending ids read better in messages, then drop duplicates
    qsort(ids, count, sizeof(uint32_t), cmp_u32);
    uint32_t unique = 0;
    for(uint32_t i = 0; i < count; i++){
        if(unique == 0 || ids[unique - 1] != ids[i]){
            ids[unique++] = ids[i];
        }
    }
    j->dep_ids = ids;
    j->dep_ids_count = unique;

    // what state is everything already in?
    int waiting = 0;
    for(uint32_t i = 0; i < j->dep_ids_count; i++){
        Job *o = state_find_job(j->dep_ids[i]);
        if(o == NULL){
            continue;
        }
        if(ended_badly(o->state)){
            snprintf(err, n, "Dependency Job %u %s", o->id, job_state_name(o->state));
            return DEPS_FAILED;
        }
        if(o->state != COMPLETED){
            waiting = 1;
        }
    }
    return waiting ? DEPS_WAIT : DEPS_READY;
}

void deps_describe(Job *j, char *buf, size_t n){
    if(n == 0){
        return;
    }
    buf[0] = '\0';

    // only what is still unfinished
    uint32_t pending = 0;
    for(uint32_t i = 0; i < j->dep_ids_count; i++){
        Job *o = state_find_job(j->dep_ids[i]);
        if(o != NULL && o->state != COMPLETED){
            pending++;
        }
    }
    if(pending == 0){
        return;
    }

    size_t off = (size_t)snprintf(buf, n, pending == 1 ? "WAITING on Job " : "WAITING on Jobs ");
    int first = 1;
    for(uint32_t i = 0; i < j->dep_ids_count; i++){
        Job *o = state_find_job(j->dep_ids[i]);
        if(o == NULL || o->state == COMPLETED){
            continue;
        }
        if(off + 16 >= n){
            snprintf(buf + off, n - off, "...");
            return;
        }
        off += (size_t)snprintf(buf + off, n - off, first ? "%u" : ", %u", o->id);
        first = 0;
    }
}

static int depends_on(Job *w, uint32_t id){
    for(uint32_t i = 0; i < w->dep_ids_count; i++){
        if(w->dep_ids[i] == id){
            return 1;
        }
    }
    return 0;
}

static int all_completed(Job *w){
    for(uint32_t i = 0; i < w->dep_ids_count; i++){
        Job *o = state_find_job(w->dep_ids[i]);
        if(o == NULL || o->state != COMPLETED){
            return 0;
        }
    }
    return 1;
}

int deps_job_ended(Job *done, EventList *ev, JobIdList *cancelled){
    int woke = 0;

    int cap = 16;
    int count = 0;
    Job **work = malloc(sizeof(Job *) * (size_t)cap);
    if(work == NULL){
        log_line("SCHEDULER", "Out of memory; jobs waiting on Job %u were not updated.", done->id);
        return 0;
    }
    work[count++] = done;

    for(int head = 0; head < count; head++){
        Job *d = work[head];

        for(Job *w = job_list; w != NULL; w = w->next){
            if(w->state != WAITING || !depends_on(w, d->id)){
                continue;
            }

            if(ended_badly(d->state)){
                w->state = CANCELLED;
                w->end_time = time(NULL);
                snprintf(w->reason, sizeof w->reason, "Dependency Job %u %s", d->id, job_state_name(d->state));
                log_line("SCHEDULER", "Job %u WAITING -> CANCELLED (dependency Job %u %s)",
                         w->id, d->id, job_state_name(d->state));
                event_list_add(ev, w->user, "Job %u CANCELLED (dependency Job %u %s).",
                               w->id, d->id, job_state_name(d->state));
                cancelled_add(cancelled, w->id);        // the caller tells its log followers after unlocking

                if(count == cap){
                    Job **bigger = realloc(work, sizeof(Job *) * (size_t)cap * 2);
                    if(bigger == NULL){
                        log_line("SCHEDULER", "Out of memory; the cancel of Job %u's dependents stops here.", w->id);
                        free(work);
                        return woke;
                    }
                    work = bigger;
                    cap *= 2;
                }
                work[count++] = w;
            }
            else if(d->state == COMPLETED && all_completed(w)){
                w->state = QUEUED;
                w->queued_since = time(NULL);
                jq_push_forced(w);
                woke++;
                log_line("SCHEDULER", "Job %u WAITING -> QUEUED (dependencies satisfied)", w->id);
                event_list_add(ev, w->user, "Job %u moved from WAITING to QUEUED (dependency satisfied).", w->id);
            }
        }
    }

    free(work);
    return woke;
}
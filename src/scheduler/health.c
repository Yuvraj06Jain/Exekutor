#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "common/log.h"
#include "common/preempt.h"
#include "scheduler/events.h"
#include "scheduler/health.h"
#include "scheduler/jobend.h"
#include "scheduler/logs.h"
#include "scheduler/queue.h"
#include "scheduler/requeue.h"
#include "scheduler/state.h"

#define HEARTBEAT_GRACE_MS 500      // a heartbeat this late still counts as on time

// Jobs that ended or went back to QUEUED during a check; their logs are updated after unlocking
typedef struct{
    uint32_t job_id;
    JobState state;
}EndedJob;

typedef struct{
    EndedJob *items;
    int count;
    int cap;
}EndedList;

static void ended_add(EndedList *l, uint32_t job_id, JobState state){
    if(l->count == l->cap){
        int new_cap = (l->cap == 0) ? 8 : l->cap * 2;
        EndedJob *bigger = realloc(l->items, sizeof(EndedJob) * (size_t)new_cap);
        if(bigger == NULL){
            log_line("SCHEDULER", "Out of memory; log followers of Job %u were not told it ended.", job_id);
            return;
        }
        l->items = bigger;
        l->cap = new_cap;
    }
    l->items[l->count].job_id = job_id;
    l->items[l->count].state = state;
    l->count++;
}

// Heartbeats missed in a row, worked out from the time since the last one arrived
static uint32_t missed_heartbeats(WorkerEntry *we, long long now){
    long long interval = HEARTBEAT_INTERVAL * 1000;
    long long late = now - we->last_heartbeat_ms - interval - HEARTBEAT_GRACE_MS;
    if(late < 0){
        return 0;
    }
    return (uint32_t)(late / interval) + 1;
}

// Every job RUNNING on a dead worker goes back to the queue, unless it has used all its attempts
static void rescue_jobs(uint32_t worker_id, JobEndWork *done, EndedList *ended){
    EventList *ev = &done->ev;
    time_t now = time(NULL);

    for(Job *j = job_list; j != NULL; j = j->next){
        if(j->state != RUNNING || j->worker_id != worker_id){
            continue;
        }
        state_release_job(j);
        j->rss_kb = 0;

        if(j->cancelled_by[0] != '\0'){
            // the kill was sent but the worker died before confirming it
            j->state = CANCELLED;
            j->end_time = now;
            log_line("SCHEDULER", "Job %u RUNNING -> LOST -> CANCELLED (cancel was pending)", j->id);
            event_list_add(ev, j->user, "Job %u RUNNING -> CANCELLED (requested by %s)", j->id, j->cancelled_by);
            ended_add(ended, j->id, CANCELLED);
            jobend_note(j, done);
        }
        else if(j->preempted_for != 0){
            // was being preempted, no attempt used
            log_line("SCHEDULER", "Job %u RUNNING -> LOST (was being preempted for Job %u)", j->id, j->preempted_for);
            preempt_victim_stopped(j);
            event_list_add(ev, j->user, "Job %u RUNNING -> QUEUED (preempted by priority 1 Job %u; not counted as an attempt).",
                           j->id, j->preempted_for);
            ended_add(ended, j->id, QUEUED);
        }
        else if(j->migrating){
            // was being migrated anyway, no attempt used
            char resume[64];
            log_line("SCHEDULER", "Job %u RUNNING -> LOST (was being migrated)", j->id);
            requeue_migrated(j);
            requeue_resume_text(j, resume, sizeof resume);
            event_list_add(ev, j->user, "Job %u stopped on Worker %u and moved back to QUEUED; %s.", j->id, worker_id, resume);
            ended_add(ended, j->id, QUEUED);
        }
        else if(j->attempts >= MAX_JOB_ATTEMPTS){
            j->state = FAILED_PERMANENT;
            j->end_time = now;
            snprintf(j->reason, MAX_REASON, "Worker %u died; all %u attempts used", worker_id, j->attempts);
            log_line("SCHEDULER", "Job %u RUNNING -> LOST -> FAILED_PERMANENT (%u of %u attempts used)",
                     j->id, j->attempts, MAX_JOB_ATTEMPTS);
            event_list_add(ev, j->user, "Job %u FAILED_PERMANENT after %u attempts.", j->id, j->attempts);
            ended_add(ended, j->id, FAILED_PERMANENT);
            jobend_note(j, done);
        }
        else{
            j->state = QUEUED;
            j->worker_id = 0;
            j->queued_since = now;
            j->peak_rss_kb = 0;
            j->page_faults = 0;
            j->cpu_ms = 0;
            // a rescued job is never dropped, even when the queue is full
            jq_push_forced(j);
            log_line("SCHEDULER", "Job %u RUNNING -> LOST -> QUEUED", j->id);
            event_list_add(ev, j->user, "Job %u (attempt %u) moved back to QUEUED.", j->id, j->attempts);
            ended_add(ended, j->id, QUEUED);
        }
    }
}

void health_check(void){
    JobEndWork done = JOB_END_WORK_INIT;
    EventList *ev = &done.ev;
    EndedList ended = {NULL, 0, 0};
    long long now = state_now_ms();

    pthread_mutex_lock(&cluster_lock);
    for(WorkerEntry *we = worker_list; we != NULL; we = we->next){
        Worker *w = &we->info;
        if(w->state == DEAD){
            continue;
        }
        w->missed_heartbeats = missed_heartbeats(we, now);

        if(w->state == ALIVE && w->missed_heartbeats >= HEARTBEAT_SUSPECT_MISSES){
            w->state = SUSPECTED;
            log_line("SCHEDULER", "Worker %u ALIVE -> SUSPECTED (missed heartbeat)", w->id);
            event_list_add_owners(ev, w->id, "WARNING: Worker %u SUSPECTED (missed heartbeat).", w->id);
        }
        // not "else if": a late check can see 3 misses at once and must not wait another round for DEAD
        if(w->missed_heartbeats >= HEARTBEAT_DEAD_MISSES){
            // SUSPECTED, or DRAINING that stopped answering
            log_line("SCHEDULER", "Worker %u %s -> DEAD (%u missed heartbeats)",
                     w->id, worker_state_name(w->state), w->missed_heartbeats);
            w->state = DEAD;
            event_list_add_owners(ev, w->id, "WARNING: Worker %u DEAD.", w->id);
            rescue_jobs(w->id, &done, &ended);
        }
    }
    pthread_mutex_unlock(&cluster_lock);

    event_list_send(ev);
    for(int i = 0; i < ended.count; i++){
        if(ended.items[i].state == QUEUED)
            logs_job_restarted(ended.items[i].job_id);
        else
            logs_job_ended(ended.items[i].job_id, ended.items[i].state);
    }
    jobend_flush(&done);
    free(ended.items);
}

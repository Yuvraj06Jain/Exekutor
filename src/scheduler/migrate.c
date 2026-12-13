#include <stdio.h>
#include <string.h>

#include "common/log.h"
#include "common/migrate.h"
#include "common/protocol.h"
#include "scheduler/clients.h"
#include "scheduler/state.h"

// ASSUMPTION: any logged in user may migrate any job 
void migrate_request(ClientEntry *c, uint32_t job_id){
    char text[MAX_REASON];

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(job_id);
    if(j == NULL){
        pthread_mutex_unlock(&cluster_lock);
        client_reply(c, REPLY_ERROR, job_id, "No such job.");
        return;
    }

    if(j->state != RUNNING){
        JobState was = j->state;
        pthread_mutex_unlock(&cluster_lock);
        snprintf(text, sizeof text, "Job %u is %s; only a RUNNING job can be migrated.", job_id, job_state_name(was));
        client_reply(c, REPLY_ERROR, job_id, text);
        return;
    }

    // cancel beats preempt, preempt beats migrate: refuse a job that is already on its way out
    char *busy = NULL;
    if(j->cancelled_by[0] != '\0')
        busy = "cancelled";
    else if(j->preempted_for != 0)
        busy = "preempted";
    else if(j->migrating)
        busy = "migrated";
    if(busy != NULL){
        pthread_mutex_unlock(&cluster_lock);
        snprintf(text, sizeof text, "Job %u is already being %s.", job_id, busy);
        client_reply(c, REPLY_ERROR, job_id, text);
        return;
    }

    uint32_t wid = j->worker_id;
    uint32_t seq = j->ckpt_seq;
    WorkerEntry *we = state_find_worker(wid);
    j->migrating = 1;       // cleared by the scheduler when the worker reports the job stopped
    pthread_mutex_unlock(&cluster_lock);

    JobCancelMsg msg = { job_id };
    if(we != NULL && worker_send(we, MSG_JOB_MIGRATE, &msg, sizeof msg) == 0){
        log_line("SCHEDULER", "Job %u RUNNING on Worker %u: migrate sent (requested by %s)", job_id, wid, c->user);
    }
    else{
        log_line("SCHEDULER", "Job %u migrate requested by %s, but Worker %u is unreachable; it is re-queued if the worker is declared DEAD.",
                 job_id, c->user, wid);
    }

    if(seq > 0)
        snprintf(text, sizeof text, "Migrating Job %u off Worker %u. It will resume from checkpoint #%u.", job_id, wid, seq);
    else
        snprintf(text, sizeof text, "Migrating Job %u off Worker %u. It has no checkpoint yet, so it will restart from the beginning.", job_id, wid);
    client_reply(c, REPLY_OK, job_id, text);
}

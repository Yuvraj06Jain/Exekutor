#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/checkpoint.h"
#include "common/deps.h"
#include "common/log.h"
#include "common/preempt.h"
#include "common/protocol.h"
#include "scheduler/cancel.h"
#include "scheduler/events.h"
#include "scheduler/logs.h"
#include "scheduler/queue.h"
#include "scheduler/state.h"

// ASSUMPTION: any logged in user may cancel any job
void cancel_request(ClientEntry *c, uint32_t job_id){
    char text[MAX_REASON];
    char owner[MAX_USERNAME + 1];

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(job_id);
    if(j == NULL){
        pthread_mutex_unlock(&cluster_lock);
        client_reply(c, REPLY_ERROR, job_id, "No such job.");
        return;
    }
    JobState was = j->state;
    memcpy(owner, j->user, sizeof owner);

    // QUEUED (or WAITING): nothing is running, so it just leaves the queue
    if(was == QUEUED || was == WAITING){
        jq_remove(j);       // a WAITING job was never in the queue
        j->state = CANCELLED;
        j->end_time = time(NULL);
        snprintf(j->cancelled_by, sizeof j->cancelled_by, "%s", c->user);
        snprintf(j->reason, sizeof j->reason, "Cancelled by %s", c->user);
        if(was == QUEUED){
            preempt_release_holds(job_id);      // held for this job can go back to the queue
        }
        EventList deps_ev = EVENT_LIST_INIT;
        JobIdList deps_cancelled = JOB_ID_LIST_INIT;
        deps_job_ended(j, &deps_ev, &deps_cancelled);   // jobs waiting on this one are cancelled too
        checkpoint_release(j);      // a migrated job may be QUEUED with its checkpoint still held
        pthread_mutex_unlock(&cluster_lock);

        log_line("SCHEDULER", "Job %u %s -> CANCELLED (requested by %s)", job_id, job_state_name(was), c->user);
        event_to_user(owner, "Job %u %s -> CANCELLED (requested by %s).", job_id, job_state_name(was), c->user);
        event_list_send(&deps_ev);
        logs_job_ended(job_id, CANCELLED);
        for(int i = 0; i < deps_cancelled.count; i++){
            logs_job_ended(deps_cancelled.ids[i], CANCELLED);
        }
        free(deps_cancelled.ids);
        client_reply(c, REPLY_OK, job_id, "Job cancelled.");
        return;
    }

    if(was == RUNNING){
        if(j->cancelled_by[0] != '\0'){
            pthread_mutex_unlock(&cluster_lock);
            snprintf(text, sizeof text, "Job %u is already being cancelled.", job_id);
            client_reply(c, REPLY_ERROR, job_id, text);
            return;
        }
        snprintf(j->cancelled_by, sizeof j->cancelled_by, "%s", c->user);
        snprintf(j->reason, sizeof j->reason, "Cancelled by %s", c->user);
        WorkerEntry *we = state_find_worker(j->worker_id);
        pthread_mutex_unlock(&cluster_lock);

        JobCancelMsg msg = { job_id };
        if(we != NULL && worker_send(we, MSG_JOB_CANCEL, &msg, sizeof msg) == 0){
            log_line("SCHEDULER", "Job %u RUNNING -> CANCELLED (kill sent, requested by %s)", job_id, c->user);
        }
        else{
            log_line("SCHEDULER", "Job %u cancel requested by %s, but its worker is unreachable; it completes if the worker is declared DEAD.",
                     job_id, c->user);
        }
        client_reply(c, REPLY_OK, job_id, "Cancel requested.");
        return;
    }

    // COMPLETED, FAILED, CANCELLED, FAILED_PERMANENT
    pthread_mutex_unlock(&cluster_lock);
    snprintf(text, sizeof text, "Job %u has already finished (%s).", job_id, job_state_name(was));
    client_reply(c, REPLY_ERROR, job_id, text);
}
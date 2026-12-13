#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common/cache.h"
#include "common/checkpoint.h"
#include "common/log.h"
#include "common/net.h"
#include "common/preempt.h"
#include "scheduler/events.h"
#include "scheduler/jobend.h"
#include "scheduler/logs.h"
#include "scheduler/requeue.h"
#include "scheduler/sched.h"
#include "scheduler/server.h"
#include "scheduler/state.h"

// HeartbeatMsg is followed by one JobTelemetry per running job; returns -1 if the worker was already declared DEAD
static int on_heartbeat(WorkerEntry *we, void *p, uint32_t len){
    HeartbeatMsg *hb = p;
    if(hb->worker_id != we->info.id){
        log_line("SCHEDULER", "Worker %u sent a heartbeat claiming id %u; ignored.", we->info.id, hb->worker_id);
        return 0;
    }
    uint32_t n = (len - sizeof(HeartbeatMsg)) / sizeof(JobTelemetry);
    JobTelemetry *t = (JobTelemetry *)((char *)p + sizeof(HeartbeatMsg));
    EventList ev = EVENT_LIST_INIT;

    pthread_mutex_lock(&cluster_lock);
    Worker *w = &we->info;
    // too late: it was declared DEAD, so drop the connection and let it register again
    if(w->state == DEAD){
        pthread_mutex_unlock(&cluster_lock);
        log_line("SCHEDULER", "Worker %u sent a heartbeat after being declared DEAD; closing its connection.", w->id);
        return -1;
    }
    w->last_heartbeat = time(NULL);
    we->last_heartbeat_ms = state_now_ms();
    w->missed_heartbeats = 0;
    if(w->state == SUSPECTED){
        w->state = ALIVE;
        log_line("SCHEDULER", "Worker %u SUSPECTED -> ALIVE (heartbeat received)", w->id);
        event_list_add_owners(&ev, w->id, "Worker %u is ALIVE again.", w->id);
    }
    w->cpu_load_pct = hb->cpu_load_pct;
    if(w->cpu_load_pct > 100){
        w->cpu_load_pct = 100;
    }
    for(uint32_t i = 0; i < n; i++){
        Job *j = state_find_job(t[i].job_id);
        // numbers only count for a job that is really running on this worker
        if(j == NULL || j->state != RUNNING || j->worker_id != w->id){
            continue;
        }
        j->rss_kb = t[i].rss_kb;
        j->peak_rss_kb = t[i].peak_rss_kb;
        j->page_faults = t[i].page_faults;
        j->cpu_ms = t[i].cpu_ms;
    }
    pthread_mutex_unlock(&cluster_lock);

    event_list_send(&ev);
    sched_trigger();
    return 0;
}

// JobOutputMsg is followed by len bytes of the job's stdout/stderr
static void on_job_output(WorkerEntry *we, void *p, uint32_t len){
    JobOutputMsg *o = p;
    if(o->len > len - sizeof(JobOutputMsg)){
        log_line("SCHEDULER", "Worker %u sent a bad output chunk for Job %u; ignored.", we->info.id, o->job_id);
        return;
    }

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(o->job_id);
    int ours = (j != NULL && j->worker_id == we->info.id);
    pthread_mutex_unlock(&cluster_lock);

    if(!ours){
        log_line("SCHEDULER", "Worker %u sent output for Job %u, which is not assigned there; ignored.",
                 we->info.id, o->job_id);
        return;
    }
    logs_append(o->job_id, (char *)p + sizeof(JobOutputMsg), o->len);
}

// only from the worker the job is running on, a stopped job's late checkpoint is dropped
static void on_checkpoint(WorkerEntry *we, void *p, uint32_t len){
    CheckpointMsg *m;
    char *data;
    if(checkpoint_msg_parse(p, len, &m, &data) < 0){
        log_line("SCHEDULER", "Worker %u sent a malformed checkpoint (%u bytes); ignored.", we->info.id, len);
        return;
    }

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(m->job_id);
    int ours = (j != NULL && j->state == RUNNING && j->worker_id == we->info.id);
    int stored = ours && checkpoint_store(j, data, m->size) == 0;
    uint32_t seq = stored ? j->ckpt_seq : 0;
    pthread_mutex_unlock(&cluster_lock);

    if(stored)
        log_line("SCHEDULER", "Job %u checkpoint #%u (%u bytes) from Worker %u", m->job_id, seq, m->size, we->info.id);
    else if(ours)
        log_line("SCHEDULER", "Job %u: out of memory, checkpoint from Worker %u not kept", m->job_id, we->info.id);
    else
        log_line("SCHEDULER", "Worker %u sent a checkpoint for Job %u, which is not running there; ignored.",
                 we->info.id, m->job_id);
}

// Only updates for a job RUNNING on this worker count; RUNNING is a no-op since the pass already set it
static void on_job_update(WorkerEntry *we, JobUpdateMsg *u){
    u->reason[MAX_REASON - 1] = '\0';

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(u->job_id);
    if(j == NULL || j->state != RUNNING || j->worker_id != we->info.id){
        pthread_mutex_unlock(&cluster_lock);
        log_line("SCHEDULER", "Worker %u sent an update for Job %u, which is not running there; ignored.",
                 we->info.id, u->job_id);
        return;
    }

    // Copied so the events can be sent after unlocking
    char owner[MAX_USERNAME + 1];
    char who[MAX_USERNAME + 1];
    memcpy(owner, j->user, sizeof owner);
    memcpy(who, j->cancelled_by, sizeof who);
    uint32_t job_id = j->id;
    uint32_t attempts = j->attempts;
    JobState new_state = (JobState)u->new_state;

    // Worker confirmed the start (after fork), so this is when the owner hears RUNNING
    if(new_state == RUNNING){
        pthread_mutex_unlock(&cluster_lock);
        // a rescued job also says which attempt this is
        if(attempts > 1){
            event_to_user(owner, "Job %u (attempt %u) RUNNING on Worker %u.", job_id, attempts, we->info.id);
        }
        else{
            event_to_user(owner, "Job %u RUNNING on Worker %u.", job_id, we->info.id);
        }
        return;
    }
    if(new_state != COMPLETED && new_state != FAILED && new_state != CANCELLED){
        pthread_mutex_unlock(&cluster_lock);
        log_line("SCHEDULER", "Worker %u reported state %s for Job %u; ignored.",
                 we->info.id, job_state_name(new_state), job_id);
        return;
    }

    // killed for a preemption, not by a user: back to the queue
    if(new_state == CANCELLED && j->preempted_for != 0 && who[0] == '\0'){
        uint32_t for_id = j->preempted_for;
        state_release_job(j);
        preempt_victim_stopped(j);
        pthread_mutex_unlock(&cluster_lock);
        event_to_user(owner, "Job %u RUNNING -> QUEUED (preempted by priority 1 Job %u; not counted as an attempt).",
                      job_id, for_id);
        logs_job_restarted(job_id);
        sched_trigger();
        return;
    }

    // stopped for a migration: back to the queue, the next start avoids this worker
    if(new_state == CANCELLED && j->migrating && who[0] == '\0'){
        char resume[64];
        state_release_job(j);
        requeue_migrated(j);
        requeue_resume_text(j, resume, sizeof resume);
        pthread_mutex_unlock(&cluster_lock);
        event_to_user(owner, "Job %u stopped on Worker %u and moved back to QUEUED; %s.", job_id, we->info.id, resume);
        logs_job_restarted(job_id);
        sched_trigger();
        return;
    }

    state_release_job(j);
    j->state = new_state;
    j->end_time = time(NULL);
    j->rss_kb = 0;
    j->peak_rss_kb = u->peak_rss_kb;
    j->cpu_ms = u->cpu_ms;
    // keep the reason cancel already stored, otherwise take the worker's
    if(new_state != CANCELLED || j->reason[0] == '\0'){
        strncpy(j->reason, u->reason, MAX_REASON - 1);
        j->reason[MAX_REASON - 1] = '\0';
    }

    if(new_state == FAILED && u->reason[0] != '\0'){
        log_line("SCHEDULER", "Job %u RUNNING -> FAILED (%s)", job_id, u->reason);
    }
    else if(new_state == CANCELLED && who[0] != '\0'){
        // the RUNNING -> CANCELLED line was logged when the kill was sent
        log_line("SCHEDULER", "Worker %u killed Job %u; resources freed.", we->info.id, job_id);
    }
    else{
        log_line("SCHEDULER", "Job %u RUNNING -> %s", job_id, job_state_name(new_state));
    }
    JobEndWork done = JOB_END_WORK_INIT;
    jobend_note(j, &done);
    pthread_mutex_unlock(&cluster_lock);

    if(new_state == COMPLETED){
        event_to_user(owner, "Job %u COMPLETED successfully.", job_id);
    }
    else if(new_state == CANCELLED && who[0] != '\0'){
        event_to_user(owner, "Job %u RUNNING -> CANCELLED (requested by %s)", job_id, who);
    }
    else if(new_state == CANCELLED){
        event_to_user(owner, "Job %u RUNNING -> CANCELLED", job_id);
    }
    else if(u->reason[0] != '\0'){
        event_to_user(owner, "Job %u FAILED. Reason: %s.", job_id, u->reason);
    }
    else{
        event_to_user(owner, "Job %u FAILED.", job_id);
    }
    logs_job_ended(job_id, new_state);
    jobend_flush(&done);
    sched_trigger();
}

// Worker typed drain or got Ctrl+C: it gets no new jobs but keeps the ones it has
static void on_drain(WorkerEntry *we){
    EventList ev = EVENT_LIST_INIT;

    pthread_mutex_lock(&cluster_lock);
    Worker *w = &we->info;
    if(w->state == ALIVE || w->state == SUSPECTED){
        log_line("SCHEDULER", "Worker %u %s -> DRAINING", w->id, worker_state_name(w->state));
        w->state = DRAINING;
        event_list_add_owners(&ev, w->id, "Worker %u DRAINING (your running job will finish there).", w->id);
    }
    pthread_mutex_unlock(&cluster_lock);

    event_list_send(&ev);
}

// ASSUMPTION: a closed connection only makes the worker SUSPECTED; the heartbeat timer declares it DEAD
static void on_disconnect(WorkerEntry *we){
    EventList ev = EVENT_LIST_INIT;

    pthread_mutex_lock(&cluster_lock);
    Worker *w = &we->info;
    // a drained worker with nothing left running is leaving normally, not failing
    if(w->state == DRAINING && w->running_jobs == 0){
        w->state = DEAD;
        log_line("SCHEDULER", "Worker %u DRAINING -> DEAD (drain complete, left the cluster)", w->id);
    }
    else if(w->state == ALIVE){
        w->state = SUSPECTED;
        log_line("SCHEDULER", "Worker %u ALIVE -> SUSPECTED (connection lost)", w->id);
        event_list_add_owners(&ev, w->id, "WARNING: Worker %u SUSPECTED (connection lost).", w->id);
    }
    pthread_mutex_unlock(&cluster_lock);
    worker_close_conn(we);

    event_list_send(&ev);
}

void worker_session(int fd, char *ip, MsgHeader *first, void *payload){
    if(first->length != sizeof(RegisterMsg)){
        log_line("SCHEDULER", "Bad REGISTER from %s (payload %u bytes); closing.", ip, first->length);
        close(fd);
        return;
    }
    RegisterMsg *reg = payload;

    pthread_mutex_lock(&cluster_lock);
    WorkerEntry *we = state_add_worker(fd, ip, reg->cores, reg->ram_mb, reg->gpus);
    // Take send_lock before releasing cluster_lock so the ACK goes out before any JOB_ASSIGN
    pthread_mutex_lock(&we->send_lock);
    pthread_mutex_unlock(&cluster_lock);

    RegisterAck ack = { we->info.id };
    int rc = send_msg(fd, MSG_REGISTER_ACK, &ack, sizeof ack);
    pthread_mutex_unlock(&we->send_lock);

    log_line("SCHEDULER", "Worker %u connected. Cores: %u, RAM: %uMB, GPU: %u",
             we->info.id, reg->cores, reg->ram_mb, reg->gpus);
    if(rc < 0){
        on_disconnect(we);
        return;
    }

    sched_trigger();

    for(;;){
        MsgHeader h;
        void *p = NULL;
        if(recv_msg(fd, &h, &p) < 0){
            break;
        }

        if(h.type == MSG_HEARTBEAT && h.length >= sizeof(HeartbeatMsg)){
            if(on_heartbeat(we, p, h.length) < 0){
                free(p);
                break;
            }
        }
        else if(h.type == MSG_JOB_UPDATE && h.length == sizeof(JobUpdateMsg)){
            on_job_update(we, p);
        }
        else if(h.type == MSG_JOB_OUTPUT && h.length >= sizeof(JobOutputMsg)){
            on_job_output(we, p, h.length);
        }
        else if(h.type == MSG_WORKER_DRAIN){
            on_drain(we);
        }
        else if(h.type == MSG_CACHE_INVENTORY && h.length % sizeof(CacheEntry) == 0){
            cache_on_inventory(we, p, h.length);
        }
        else if(h.type == MSG_CACHE_MISS && h.length == sizeof(CacheMissMsg)){
            cache_on_miss(we, p);
        }
        else if(h.type == MSG_CHECKPOINT){
            on_checkpoint(we, p, h.length);
        }
        else{
            log_line("SCHEDULER", "Worker %u sent unexpected message type %u (%u bytes); ignored.",
                     we->info.id, h.type, h.length);
        }
        free(p);
    }

    on_disconnect(we);
}

#include <stdio.h>
#include <time.h>

#include "common/log.h"
#include "scheduler/queue.h"
#include "scheduler/requeue.h"

void requeue_resume_text(Job *j, char *buf, size_t n){
    if(j->ckpt_seq > 0)
        snprintf(buf, n, "it resumes from checkpoint #%u", j->ckpt_seq);
    else
        snprintf(buf, n, "it starts again from the beginning (no checkpoint)");
}

void requeue_migrated(Job *j){
    uint32_t from = j->worker_id;
    j->state = QUEUED;
    j->worker_id = 0;
    j->migrating = 0;
    j->migrated_from = from;
    j->queued_since = time(NULL);
    if(j->attempts > 0)
        j->attempts--;
    j->rss_kb = 0;
    j->peak_rss_kb = 0;
    j->page_faults = 0;
    j->cpu_ms = 0;
    j->reason[0] = '\0';
    jq_push_forced(j);

    char resume[64];
    requeue_resume_text(j, resume, sizeof resume);
    log_line("SCHEDULER", "Job %u RUNNING -> QUEUED (migrated off Worker %u, attempt not counted, %s)", j->id, from, resume);
}

#include <stdlib.h>

#include "common/checkpoint.h"
#include "common/preempt.h"
#include "scheduler/jobend.h"
#include "scheduler/logs.h"
#include "scheduler/sched.h"

void jobend_note(Job *j, JobEndWork *w){
    w->woken += deps_job_ended(j, &w->ev, &w->cancelled);
    preempt_release_holds(j->id);
    checkpoint_release(j);
}

void jobend_flush(JobEndWork *w){
    event_list_send(&w->ev);
    for(int i = 0; i < w->cancelled.count; i++)
        logs_job_ended(w->cancelled.ids[i], CANCELLED);
    free(w->cancelled.ids);
    w->cancelled.ids = NULL;
    w->cancelled.count = w->cancelled.cap = 0;
    if(w->woken > 0)
        sched_trigger();
    w->woken = 0;
}

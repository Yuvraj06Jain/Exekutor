#ifndef SCHEDULER_JOBEND_H
#define SCHEDULER_JOBEND_H

#include "common/deps.h"
#include "scheduler/events.h"

// collected under cluster_lock, sent after unlocking
typedef struct{
    EventList ev;
    JobIdList cancelled;    // by a dependency cascade
    int woken;
}JobEndWork;

#define JOB_END_WORK_INIT {EVENT_LIST_INIT, JOB_ID_LIST_INIT, 0}

// j just reached a final state. cluster_lock held
void jobend_note(Job *j, JobEndWork *w);

// without cluster_lock
void jobend_flush(JobEndWork *w);

#endif

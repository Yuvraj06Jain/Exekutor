// Job dependencies and groups (scheduler only). Implemented in scheduler/deps.c.

#ifndef COMMON_DEPS_H
#define COMMON_DEPS_H

#include <stddef.h>
#include <stdint.h>
#include "common/types.h"
#include "scheduler/events.h"

#define DEPS_ERROR  -1      // reject the submit, err says why
#define DEPS_READY   0      // queue the job as usual
#define DEPS_WAIT    1      // job starts WAITING (not in the queue)
#define DEPS_FAILED  2      // a dependency already failed/cancelled, job starts CANCELLED

// Job ids collected under cluster_lock and handled after unlocking
typedef struct{
    uint32_t *ids;
    int count;
    int cap;
}JobIdList;

#define JOB_ID_LIST_INIT {NULL, 0, 0}

// before state_add_job(): checks ids/groups and fills j->dep_ids (malloc'd). cluster_lock held
int deps_resolve(Job *j, char *err, size_t n);

// "WAITING on Job 1" / "WAITING on Jobs 1, 4", "" if not waiting. cluster_lock held
void deps_describe(Job *j, char *buf, size_t n);

// call once when a job becomes COMPLETED/FAILED/FAILED_PERMANENT/CANCELLED. cluster_lock held
// wakes waiting jobs with jq_push_forced(), cascades CANCELLED, returns how many became QUEUED
// adds every job it cancels to cancelled: the caller runs logs_job_ended() for each after unlocking
int deps_job_ended(Job *done, EventList *ev, JobIdList *cancelled);

#endif

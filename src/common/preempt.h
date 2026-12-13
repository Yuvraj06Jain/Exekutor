// Preemption (scheduler only). Implemented in scheduler/preempt.c.

#ifndef COMMON_PREEMPT_H
#define COMMON_PREEMPT_H

#include <stdint.h>
#include "common/types.h"
#include "scheduler/state.h"

// One victim to kill; MSG_JOB_PREEMPT is sent after cluster_lock is released
typedef struct{
    WorkerEntry *worker;
    uint32_t job_id;
}PreemptKill;

// pass step 1: 1 if j was preempted and the job it made room for hasn't started yet. cluster_lock held
int preempt_on_hold(Job *j);

// pass step 5a: priority 1 job j fits nowhere. Picks a worker and just enough preemptible victims
// (lowest priority first, newest first among equals), fills kills, returns how many (0 = none). cluster_lock held
int preempt_try(Job *j, PreemptKill *kills, int max);

// victim's CANCELLED update with preempted_for != 0: back to QUEUED without using up an attempt. cluster_lock held
void preempt_victim_stopped(Job *victim);

// job_id will never start (cancelled/failed while QUEUED): free the jobs held for it. cluster_lock held
void preempt_release_holds(uint32_t job_id);

#endif

#ifndef SCHEDULER_QUOTA_H
#define SCHEDULER_QUOTA_H

#include "common/types.h"

// all called from sched_pass with cluster_lock held

void quota_begin(Job **queued, int n);

// 1 = skip j this pass
int quota_skip(Job *j);

void quota_job_started(Job *j);

void quota_end(void);

#endif

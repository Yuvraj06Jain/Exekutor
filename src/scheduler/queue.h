#ifndef SCHEDULER_QUEUE_H
#define SCHEDULER_QUEUE_H

#include "common/types.h"

void jq_init(void);

// Non-blocking: returns -1 at once when 1024 jobs are queued
int jq_try_push(Job *j);

// For jobs the scheduler re-queues itself; never fails, may exceed the capacity
void jq_push_forced(Job *j);

int jq_remove(Job *j);

int jq_snapshot(Job **out, int max);

int jq_count(void);

#endif

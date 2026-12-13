#ifndef SCHEDULER_REQUEUE_H
#define SCHEDULER_REQUEUE_H

#include <stddef.h>
#include "common/types.h"

// migrated job stopped: back to QUEUED without using an attempt. cluster_lock held, resources already released
void requeue_migrated(Job *j);

// "it resumes from checkpoint #5" or "it starts again from the beginning (no checkpoint)"
void requeue_resume_text(Job *j, char *buf, size_t n);

#endif

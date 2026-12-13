#ifndef SCHEDULER_JOBINFO_H
#define SCHEDULER_JOBINFO_H

#include <stddef.h>

#include "common/types.h"

// Writes the status text for one job into buf; call with cluster_lock held
void jobinfo_format(Job *j, char *buf, size_t n);

#endif

#ifndef SCHEDULER_SCHED_H
#define SCHEDULER_SCHED_H

#include "scheduler/config.h"

int sched_start(SchedulerAlgo algo);

// Never blocks; triggers that arrive while the thread is busy collapse into one extra pass
void sched_trigger(void);

#endif

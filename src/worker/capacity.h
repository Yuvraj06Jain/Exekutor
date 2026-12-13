#ifndef WORKER_CAPACITY_H
#define WORKER_CAPACITY_H

#include "worker/config.h"

int machine_cores(void);
long long machine_ram_mb(void);

//clamp cores and ram to machine limits
void clamp_capacity(WorkerConfig *cfg);

#endif

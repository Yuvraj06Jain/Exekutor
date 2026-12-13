#ifndef WORKER_CONNECT_H
#define WORKER_CONNECT_H

#include <stdint.h>
#include "worker/config.h"

//finds scheduler (udp first, cl fallback 2nd) and opens tcp conn 
int connect_to_scheduler(WorkerConfig *cfg);

//sends the worker's capacity and waits for the scheduler to assign a worker id
int register_with_scheduler(int sock, WorkerConfig *cfg, uint32_t *worker_id);

#endif
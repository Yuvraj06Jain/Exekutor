#ifndef SCHEDULER_CANCEL_H
#define SCHEDULER_CANCEL_H

#include <stdint.h>

#include "scheduler/clients.h"

// cancel <id> from a client; call without cluster_lock held
void cancel_request(ClientEntry *c, uint32_t job_id);

#endif

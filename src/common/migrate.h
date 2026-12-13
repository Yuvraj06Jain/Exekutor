// Live job migration (scheduler only). Implemented in scheduler/migrate.c.

#ifndef COMMON_MIGRATE_H
#define COMMON_MIGRATE_H

#include <stdint.h>
#include "scheduler/clients.h"

// migrate <id>: RUNNING jobs only, sets j->migrating and sends MSG_JOB_MIGRATE. Without cluster_lock
void migrate_request(ClientEntry *c, uint32_t job_id);

#endif

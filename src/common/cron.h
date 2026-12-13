// Recurring (cron) jobs (scheduler only). Implemented in scheduler/cron.c.
// All of these are called without cluster_lock held.

#ifndef COMMON_CRON_H
#define COMMON_CRON_H

#include <stdint.h>
#include "common/types.h"
#include "scheduler/clients.h"

// submit with -every: registers a template, replies REPLY_CRON_OK with its id
void cron_submit(ClientEntry *c, JobSpec *spec, int is_path_command);

// crons
void cron_list_request(ClientEntry *c);

// cancel-cron <id>, stops future copies only
void cron_cancel_request(ClientEntry *c, uint32_t template_id);

// called before every pass, queues a copy of every due template, returns how many
// copies go in with jq_push_forced() so a full queue never silently drops a run
int cron_tick(void);

#endif

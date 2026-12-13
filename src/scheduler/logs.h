#ifndef SCHEDULER_LOGS_H
#define SCHEDULER_LOGS_H

#include <stdint.h>

#include "common/protocol.h"
#include "scheduler/clients.h"

// Keeps each job's recent output and the clients following it. Call all of these without cluster_lock held

// New output from a worker for this job
void logs_append(uint32_t job_id, char *data, uint32_t len);

// Job reached a final state; followers get a MSG_LOGS_END
void logs_job_ended(uint32_t job_id, JobState final_state);

// logs <id> [-f]
void logs_request(ClientEntry *c, LogsReq *r);

// Ctrl+C during logs -f
void logs_stop(ClientEntry *c, uint32_t job_id);

// Client disconnected; drop it from every follower list
void logs_client_gone(ClientEntry *c);

// Job was re-queued after its worker died; forget the old attempt's output
void logs_job_restarted(uint32_t job_id);

#endif

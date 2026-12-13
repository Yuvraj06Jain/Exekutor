#ifndef WORKER_TELEMETRY_H
#define WORKER_TELEMETRY_H

#include <stdint.h>
#include <sys/types.h>

#include "common/protocol.h"

//machine load as 0-100 (load avg/cores)
uint32_t cpu_load_pct(void);

//fills rss, peak rss, page faults and cpu ms of one process, peak never goes down, job_id is untouched
int telemetry_read(pid_t pid, JobTelemetry *t);

#endif

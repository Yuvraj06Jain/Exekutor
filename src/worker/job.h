#ifndef WORKER_JOB_H
#define WORKER_JOB_H

#include <stdint.h>

#include "common/protocol.h"

#define MAX_JOBS 64                //max jobs a worker can run at once

//starts the assigned job in a child process and reports running
int job_start(int sock, uint32_t worker_id, char *tag, JobAssignMsg *a);

//no of jobs currently running (sent in every heartbeat)
uint32_t jobs_running(void);

//copies the latest telemetry of every running job into out, rets how many
int jobs_fill_telemetry(JobTelemetry *out, int max);

//a MSG_BINARY_DATA was stored- start the job it was sent for and any other job waiting for the same hash
int job_binary_arrived(int sock, uint32_t worker_id, char *tag, uint32_t job_id, char *hash);

//file for a waiting job could not be stored,fail it
int job_binary_failed(int sock, uint32_t worker_id, char *tag, uint32_t job_id);

//1 if a job still needs cached program with this hash
int jobs_using_hash(char *hash);

//same as cancel but job is reported as preempted
int job_preempt(char *tag, uint32_t job_id);

//kills a running job, tick reaps it and reports cancelled. rets 1 if the job was running here
int job_cancel(char *tag, uint32_t job_id);

//keeps a MSG_CHECKPOINT_RESTORE payload until that job's MSG_JOB_ASSIGN arrives
void job_checkpoint_restore(char *tag, void *payload, uint32_t len);

//SIGTERM now and SIGKILL after MIGRATE_KILL_DELAY s, reported as canclled "stopped for migration"
int job_migrate(char *tag, uint32_t job_id);

//called every loop tick-enforces wallclock and memory limits, samples telemetry, sends new op and reports jobs that finished
int jobs_tick(int sock, uint32_t worker_id, char *tag);

//kills every running job and removes its dir without reporting anything (used when scheduler conn is lost)
int jobs_kill_all(void);

#endif

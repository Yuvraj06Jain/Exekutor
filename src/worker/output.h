#ifndef WORKER_OUTPUT_H
#define WORKER_OUTPUT_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

//sends new bytes of job's output.log to scheduler as MSG_JOB_OUTPUT msgs
int output_send_new(int sock, uint32_t job_id, off_t *offset, size_t max_bytes);

#endif
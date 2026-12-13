#ifndef WORKER_HEARTBEAT_H
#define WORKER_HEARTBEAT_H

#include <stdint.h>

//sends cpu load,running job count, one telemetry entry per running job
int heartbeat_send(int sock, uint32_t worker_id);

#endif

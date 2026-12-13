#ifndef WORKER_LOOP_H
#define WORKER_LOOP_H

#include <stdint.h>

#define LOOP_LOST 0 //run_loop returned bcz scheduler conn was lost
#define LOOP_STOP 1 //run_loop returned bcz worker was forced to stop (ctrl c twice)
#define LOOP_DRAINED 2 //draining finished, no jobs left

//monotonic clock in ms
long long now_ms(void);

void loop_install_signal_handlers(void);
int  loop_stop_requested(void);   //true after first ctrl c
int  loop_draining(void);

//heartbeats, incoming msgs, job handling. returns when the scheduler connection is lost, drain finishes or a force quit is requested
int run_loop(int sock, uint32_t worker_id, char *tag);

#endif
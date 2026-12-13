// UDP discovery 2C

// scheduler  - discovery_responder_start()
// worker     - discovery_find_scheduler()
// client     - discovery_find_scheduler()

#ifndef COMMON_DISCOVERY_H
#define COMMON_DISCOVERY_H

#include <stddef.h>

// Sets the name printed in the log lines that discovery_find_scheduler() writes WORKER or CLIENT
void discovery_set_log_tag(char *tag);

// Looks for the scheduler (used by the worker and the client)
int discovery_find_scheduler(int udp_port, char *ip_out, size_t ip_len, int *tcp_port_out);

// Starts answering discovery requests (used by the scheduler).
int discovery_responder_start(int udp_port, int tcp_port);

#endif
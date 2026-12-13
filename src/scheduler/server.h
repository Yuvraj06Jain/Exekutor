#ifndef SCHEDULER_SERVER_H
#define SCHEDULER_SERVER_H

#include "common/protocol.h"

void server_run(int listen_fd);

void worker_session(int fd, char *ip, MsgHeader *first, void *payload);
void client_session(int fd, char *ip, MsgHeader *first, void *payload);

#endif

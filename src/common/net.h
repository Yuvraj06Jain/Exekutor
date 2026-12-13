#ifndef COMMON_NET_H
#define COMMON_NET_H

#include <stddef.h>
#include <stdint.h>
#include "common/protocol.h"

int write_all(int fd, void *buf, size_t n);
int read_all(int fd, void *buf, size_t n);


int send_msg(int fd, uint32_t type, void *payload, uint32_t len);


int recv_msg(int fd, MsgHeader *h, void **payload);

int tcp_listen(int port);
int tcp_connect(char *ip, int port);

#endif

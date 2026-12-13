#ifndef SCHEDULER_CLIENTS_H
#define SCHEDULER_CLIENTS_H

#include <pthread.h>
#include "common/types.h"

// fd is used/closed only under send_lock; refs is guarded by the registry lock, last reference frees the entry
typedef struct ClientEntry{
    char user[MAX_USERNAME + 1];
    int fd;
    pthread_mutex_t send_lock;
    int refs;
    struct ClientEntry *next;
}ClientEntry;

// Every login gets its own entry (two clients with the same name are both kept); the session holds the first reference
ClientEntry *client_register(int fd, char *user);

void client_unregister(ClientEntry *c);

int client_send(ClientEntry *c, uint32_t type, void *payload, uint32_t len);

// Sends a MSG_REPLY (REPLY_OK / REPLY_QUEUE_FULL / REPLY_ERROR) with a short text
int client_reply(ClientEntry *c, int32_t code, uint32_t id, char *text);

// Sends to every client logged in as user; returns how many got it. Call without cluster_lock held
int clients_send_to_user(char *user, uint32_t type, void *payload, uint32_t len);

#endif

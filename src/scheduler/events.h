#ifndef SCHEDULER_EVENTS_H
#define SCHEDULER_EVENTS_H

#include <stdint.h>
#include <stddef.h>

#include "common/types.h"

// Sends "[Event] ..." to every client logged in as user; call without cluster_lock held
// ASSUMPTION: events for a user with no connected client are dropped
void event_to_user(char *user, char *fmt, ...);

// Events collected while cluster_lock is held and sent after unlocking
typedef struct{
    char user[MAX_USERNAME + 1];
    char text[MAX_REASON];
}PendingEvent;

typedef struct{
    PendingEvent *items;
    int count;
    int cap;
}EventList;

#define EVENT_LIST_INIT {NULL, 0, 0}

// Safe with cluster_lock held; the exact same line for the same user is only kept once
void event_list_add(EventList *l, char *user, char *fmt, ...);

// Same event for every owner of a job RUNNING on this worker; call with cluster_lock held
void event_list_add_owners(EventList *l, uint32_t worker_id, char *fmt, ...);

// Sends everything in the list and empties it; call without cluster_lock held
void event_list_send(EventList *l);

#endif

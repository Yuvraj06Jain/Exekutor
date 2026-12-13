#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "scheduler/clients.h"
#include "scheduler/events.h"
#include "scheduler/state.h"

void event_to_user(char *user, char *fmt, ...){
    char line[MAX_REASON + 128];
    int off = snprintf(line, sizeof line, "[Event] ");

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + off, sizeof line - (size_t)off, fmt, ap);
    va_end(ap);

    clients_send_to_user(user, MSG_EVENT, line, (uint32_t)strlen(line));
}

static void list_push(EventList *l, char *user, char *text){
    for(int i = 0; i < l->count; i++){
        if(strcmp(l->items[i].user, user) == 0 && strcmp(l->items[i].text, text) == 0){
            return;
        }
    }
    if(l->count == l->cap){
        int cap = (l->cap == 0) ? 8 : l->cap * 2;
        PendingEvent *p = realloc(l->items, sizeof(PendingEvent) * (size_t)cap);
        if(p == NULL){
            return;
        }
        l->items = p;
        l->cap = cap;
    }
    PendingEvent *e = &l->items[l->count];
    strncpy(e->user, user, MAX_USERNAME);
    e->user[MAX_USERNAME] = '\0';
    strncpy(e->text, text, MAX_REASON - 1);
    e->text[MAX_REASON - 1] = '\0';
    l->count++;
}

void event_list_add(EventList *l, char *user, char *fmt, ...){
    char text[MAX_REASON];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    list_push(l, user, text);
}

void event_list_add_owners(EventList *l, uint32_t worker_id, char *fmt, ...){
    char text[MAX_REASON];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);

    for(Job *j = job_list; j != NULL; j = j->next){
        if(j->state == RUNNING && j->worker_id == worker_id){
            list_push(l, j->user, text);
        }
    }
}

void event_list_send(EventList *l){
    for(int i = 0; i < l->count; i++){
        event_to_user(l->items[i].user, "%s", l->items[i].text);
    }
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

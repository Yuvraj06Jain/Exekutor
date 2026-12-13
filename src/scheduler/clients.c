#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "common/log.h"
#include "common/net.h"
#include "scheduler/clients.h"

// Held only for list work and refs, never while sending
static pthread_mutex_t clients_lock = PTHREAD_MUTEX_INITIALIZER;
static ClientEntry *client_list = NULL;

static void client_put(ClientEntry *c){
    pthread_mutex_lock(&clients_lock);
    int left = --c->refs;
    pthread_mutex_unlock(&clients_lock);
    if(left == 0){
        pthread_mutex_destroy(&c->send_lock);
        free(c);
    }
}

ClientEntry *client_register(int fd, char *user){
    ClientEntry *c = calloc(1, sizeof *c);
    if(!c){
        log_line("SCHEDULER", "Out of memory.");
        exit(1);
    }
    strncpy(c->user, user, MAX_USERNAME);
    c->fd = fd;
    c->refs = 1;
    pthread_mutex_init(&c->send_lock, NULL);

    pthread_mutex_lock(&clients_lock);
    c->next = client_list;
    client_list = c;
    pthread_mutex_unlock(&clients_lock);
    return c;
}

void client_unregister(ClientEntry *c){
    pthread_mutex_lock(&clients_lock);
    for(ClientEntry **pp = &client_list; *pp; pp = &(*pp)->next){
        if(*pp == c){
            *pp = c->next;
            break;
        }
    }
    pthread_mutex_unlock(&clients_lock);

    // Close under send_lock so a sender still holding a reference either finishes first or sees fd == -1
    pthread_mutex_lock(&c->send_lock);
    close(c->fd);
    c->fd = -1;
    pthread_mutex_unlock(&c->send_lock);

    client_put(c);
}

int client_send(ClientEntry *c, uint32_t type, void *payload, uint32_t len){
    pthread_mutex_lock(&c->send_lock);
    int rc = -1;
    if(c->fd >= 0){
        rc = send_msg(c->fd, type, payload, len);
        // a half-sent message breaks the stream, so end the session; its reader thread does the cleanup
        if(rc < 0){
            shutdown(c->fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&c->send_lock);
    return rc;
}

int client_reply(ClientEntry *c, int32_t code, uint32_t id, char *text){
    ReplyMsg r;
    memset(&r, 0, sizeof r);
    r.code = code;
    r.id = id;
    strncpy(r.text, text, MAX_REASON - 1);
    return client_send(c, MSG_REPLY, &r, sizeof r);
}

int clients_send_to_user(char *user, uint32_t type, void *payload, uint32_t len){
    // Take a reference on each match so none is freed while we send without the lock
    pthread_mutex_lock(&clients_lock);
    int n = 0;
    for(ClientEntry *c = client_list; c; c = c->next)
        if(strcmp(c->user, user) == 0)
            n++;
    ClientEntry **targets = n ? malloc(sizeof(ClientEntry *) * (size_t)n) : NULL;
    if(!targets){
        pthread_mutex_unlock(&clients_lock);
        return 0;
    }
    int k = 0;
    for(ClientEntry *c = client_list; c; c = c->next){
        if(strcmp(c->user, user) == 0){
            c->refs++;
            targets[k++] = c;
        }
    }
    pthread_mutex_unlock(&clients_lock);

    int sent = 0;
    for(int i = 0; i < k; i++){
        if(client_send(targets[i], type, payload, len) == 0)
            sent++;
        client_put(targets[i]);
    }
    free(targets);
    return sent;
}

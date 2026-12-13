#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "common/protocol.h"
#include "scheduler/logs.h"
#include "scheduler/state.h"

#define CHUNK_BYTES 32768       // most output sent in one MSG_LOGS_DATA

typedef struct JobLog{
    uint32_t job_id;
    char *ring;                 // allocated when the first output arrives
    uint64_t total;
    int ended;
    JobState final_state;
    struct JobLog *next;
}JobLog;

typedef struct Follower{
    ClientEntry *client;
    JobLog *log;
    uint64_t next;
    struct Follower *next_f;
}Follower;

// Lock order: push_lock -> logs_lock
static pthread_mutex_t logs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t push_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static int dirty = 0;           // new output, a job ended or a follower arrived since the last round
static JobLog *logs = NULL;
static Follower *followers = NULL;
static pthread_once_t pusher_once = PTHREAD_ONCE_INIT;

static int is_final(JobState s){
    return s == COMPLETED || s == FAILED || s == CANCELLED || s == FAILED_PERMANENT;
}

// Call with logs_lock held creates the entry on first use
static JobLog *get_log(uint32_t job_id){
    for(JobLog *l = logs; l != NULL; l = l->next){
        if(l->job_id == job_id){
            return l;
        }
    }
    JobLog *l = calloc(1, sizeof *l);
    if(l == NULL){
        return NULL;
    }
    l->job_id = job_id;
    l->next = logs;
    logs = l;
    return l;
}

// First byte of the log that is still in memory
static uint64_t oldest_byte(JobLog *l){
    return (l->total > LOG_BUFFER_BYTES) ? l->total - LOG_BUFFER_BYTES : 0;
}

// Copies bytes [from, from + n) out of the ring, from must not be older than oldest_byte()
static void copy_out(JobLog *l, uint64_t from, uint32_t n, char *out){
    uint32_t pos = (uint32_t)(from % LOG_BUFFER_BYTES);
    uint32_t first = LOG_BUFFER_BYTES - pos;
    if(first > n){
        first = n;
    }
    memcpy(out, l->ring + pos, first);
    memcpy(out + first, l->ring, n - first);
}

static void wake_pusher(void){
    dirty = 1;
    pthread_cond_signal(&wake);
}

//sending 

static void send_data(ClientEntry *c, uint32_t job_id, char *data, uint32_t len){
    JobOutputMsg h = { job_id, len };
    char *msg = malloc(sizeof h + len);
    if(msg == NULL){
        return;
    }
    memcpy(msg, &h, sizeof h);
    memcpy(msg + sizeof h, data, len);
    client_send(c, MSG_LOGS_DATA, msg, (uint32_t)sizeof h + len);
    free(msg);
}

static void send_end(ClientEntry *c, uint32_t job_id, JobState state){
    LogsEnd e = { job_id, (uint32_t)state };
    client_send(c, MSG_LOGS_END, &e, sizeof e);
}

// State of a job right now (QUEUED if it is unknown)
static JobState job_state_now(uint32_t job_id){
    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(job_id);
    JobState s = j ? j->state : QUEUED;
    pthread_mutex_unlock(&cluster_lock);
    return s;
}

// the pusher thread: sends new output to followers, so a worker thread never waits on a client socket

typedef struct{
    ClientEntry *client;
    uint32_t job_id;
    char *data;                 // NULL means end of the follow
    uint32_t len;
    JobState end_state;
}Push;

typedef struct{
    Push *items;
    int count;
    int cap;
}PushList;

static int push_add(PushList *l, ClientEntry *c, uint32_t job_id, char *data, uint32_t len, JobState st){
    if(l->count == l->cap){
        int cap = (l->cap == 0) ? 16 : l->cap * 2;
        Push *bigger = realloc(l->items, sizeof(Push) * (size_t)cap);
        if(bigger == NULL){
            return -1;
        }
        l->items = bigger;
        l->cap = cap;
    }
    Push *p = &l->items[l->count++];
    p->client = c;
    p->job_id = job_id;
    p->data = data;
    p->len = len;
    p->end_state = st;
    return 0;
}

static void collect(PushList *out){
    Follower **pp = &followers;
    while(*pp != NULL){
        Follower *f = *pp;
        JobLog *l = f->log;

        // too far behind for the ring the gap is lost
        if(f->next < oldest_byte(l)){
            f->next = oldest_byte(l);
        }
        while(f->next < l->total){
            uint64_t left = l->total - f->next;
            uint32_t n = (left > CHUNK_BYTES) ? CHUNK_BYTES : (uint32_t)left;
            char *copy = malloc(n);
            if(copy == NULL){
                break;
            }
            copy_out(l, f->next, n, copy);
            if(push_add(out, f->client, l->job_id, copy, n, l->final_state) < 0){
                free(copy);
                break;
            }
            f->next += n;
        }

        if(l->ended && f->next >= l->total && push_add(out, f->client, l->job_id, NULL, 0, l->final_state) == 0){
            *pp = f->next_f;
            free(f);
            continue;
        }
        pp = &f->next_f;
    }
}

static void *pusher_thread(void *arg){
    (void)arg;
    for(;;){
        pthread_mutex_lock(&logs_lock);
        while(!dirty){
            pthread_cond_wait(&wake, &logs_lock);
        }
        dirty = 0;
        pthread_mutex_unlock(&logs_lock);

        pthread_mutex_lock(&push_lock);
        PushList list = {NULL, 0, 0};
        pthread_mutex_lock(&logs_lock);
        collect(&list);
        pthread_mutex_unlock(&logs_lock);

        for(int i = 0; i < list.count; i++){
            Push *p = &list.items[i];
            if(p->data != NULL){
                send_data(p->client, p->job_id, p->data, p->len);
                free(p->data);
            }
            else{
                send_end(p->client, p->job_id, p->end_state);
            }
        }
        pthread_mutex_unlock(&push_lock);
        free(list.items);
    }
    return NULL;
}

// Started the first time somebody follows a job so main.c needs no init call
static void start_pusher(void){
    pthread_t t;
    if(pthread_create(&t, NULL, pusher_thread, NULL) != 0){
        log_line("SCHEDULER", "Cannot start the log pusher thread; logs -f will not stream.");
        return;
    }
    pthread_detach(t);
}

static int remove_followers(ClientEntry *c, uint32_t job_id){
    int removed = 0;
    Follower **pp = &followers;
    while(*pp != NULL){
        Follower *f = *pp;
        if(f->client == c && (job_id == 0 || f->log->job_id == job_id)){
            *pp = f->next_f;
            free(f);
            removed++;
        }
        else{
            pp = &f->next_f;
        }
    }
    return removed;
}

// Waits for the round the pusher may be in the middle of so nothing is sent to c afterwards
static void wait_for_pusher(void){
    pthread_mutex_lock(&push_lock);
    pthread_mutex_unlock(&push_lock);
}

//the functions logs.h has

void logs_append(uint32_t job_id, char *data, uint32_t len){
    if(len == 0){
        return;
    }
    pthread_mutex_lock(&logs_lock);
    JobLog *l = get_log(job_id);
    if(l != NULL && l->ring == NULL){
        l->ring = malloc(LOG_BUFFER_BYTES);
    }
    if(l == NULL || l->ring == NULL){
        pthread_mutex_unlock(&logs_lock);
        log_line("SCHEDULER", "Out of memory; output of Job %u was dropped.", job_id);
        return;
    }

    // a chunk bigger than the ring:only its last part can be kept
    if(len > LOG_BUFFER_BYTES){
        uint32_t skip = len - LOG_BUFFER_BYTES;
        data += skip;
        l->total += skip;
        len = LOG_BUFFER_BYTES;
    }
    uint32_t pos = (uint32_t)(l->total % LOG_BUFFER_BYTES);
    uint32_t first = LOG_BUFFER_BYTES - pos;
    if(first > len){
        first = len;
    }
    memcpy(l->ring + pos, data, first);
    memcpy(l->ring, data + first, len - first);
    l->total += len;

    wake_pusher();
    pthread_mutex_unlock(&logs_lock);
}

void logs_job_ended(uint32_t job_id, JobState final_state){
    pthread_mutex_lock(&logs_lock);
    JobLog *l = get_log(job_id);
    if(l != NULL){
        l->ended = 1;
        l->final_state = final_state;
    }
    wake_pusher();
    pthread_mutex_unlock(&logs_lock);
}

void logs_request(ClientEntry *c, LogsReq *r){
    uint32_t id = r->job_id;

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(id);
    int known = (j != NULL);
    JobState st = known ? j->state : QUEUED;
    pthread_mutex_unlock(&cluster_lock);

    // ASSUMPTION: any logged in user may read any jobs output
    if(!known){
        client_reply(c, REPLY_ERROR, id, "No such job.");
        return;
    }

    pthread_once(&pusher_once, start_pusher);

    pthread_mutex_lock(&logs_lock);
    JobLog *l = get_log(id);
    if(l == NULL){
        pthread_mutex_unlock(&logs_lock);
        client_reply(c, REPLY_ERROR, id, "Out of memory.");
        return;
    }
    // the job already finished but logs_job_ended() has not run, do not wait for it
    if(is_final(st) && !l->ended){
        l->ended = 1;
        l->final_state = st;
    }

    if(r->follow){
        remove_followers(c, id);        // never follow the same job twice
        Follower *f = calloc(1, sizeof *f);
        if(f == NULL){
            pthread_mutex_unlock(&logs_lock);
            client_reply(c, REPLY_ERROR, id, "Out of memory.");
            return;
        }
        f->client = c;
        f->log = l;
        f->next = oldest_byte(l);       // starts with what is stored then keeps going
        f->next_f = followers;
        followers = f;
        wake_pusher();
        pthread_mutex_unlock(&logs_lock);

        log_line("SCHEDULER", "Client '%s' following Job %u logs", c->user, id);
        return;
    }

    // plain logs- copy what is stored send it after unlocking then say it is over
    uint64_t from = oldest_byte(l);
    uint32_t n = (uint32_t)(l->total - from);
    char *copy = (n > 0) ? malloc(n) : NULL;
    if(n > 0 && copy == NULL){
        pthread_mutex_unlock(&logs_lock);
        client_reply(c, REPLY_ERROR, id, "Out of memory.");
        return;
    }
    if(n > 0){
        copy_out(l, from, n, copy);
    }
    JobState end_state = l->ended ? l->final_state : st;
    pthread_mutex_unlock(&logs_lock);

    for(uint32_t off = 0; off < n; off += CHUNK_BYTES){
        uint32_t part = (n - off > CHUNK_BYTES) ? CHUNK_BYTES : n - off;
        send_data(c, id, copy + off, part);
    }
    free(copy);
    send_end(c, id, end_state);
}

void logs_stop(ClientEntry *c, uint32_t job_id){
    pthread_mutex_lock(&logs_lock);
    int removed = remove_followers(c, job_id);
    pthread_mutex_unlock(&logs_lock);

    // already ended- the pusher has sent or  is sedning the end message itself
    if(removed == 0){
        return;
    }
    wait_for_pusher();      // so no output arrives after the end message
    send_end(c, job_id, job_state_now(job_id));
    log_line("SCHEDULER", "Client '%s' stopped following Job %u logs", c->user, job_id);
}

void logs_client_gone(ClientEntry *c){
    pthread_mutex_lock(&logs_lock);
    remove_followers(c, 0);
    pthread_mutex_unlock(&logs_lock);
    wait_for_pusher();      // the caller frees c right after this returns
}


void logs_job_restarted(uint32_t job_id){
        pthread_mutex_lock(&logs_lock);
        for(JobLog *l = logs; l != NULL; l = l->next){
            if(l->job_id != job_id){
                continue;
            }
            l->total = 0;
            l->ended = 0;
            // followers start again from the new attempts first byte
            for(Follower *f = followers; f != NULL; f = f->next_f){
                if(f->log == l){
                    f->next = 0;
                }
            }
            break;
        }
        pthread_mutex_unlock(&logs_lock);
    }
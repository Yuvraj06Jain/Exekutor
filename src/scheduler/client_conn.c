#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "common/cache.h"
#include "common/cron.h"
#include "common/deps.h"
#include "common/log.h"
#include "common/migrate.h"
#include "common/net.h"
#include "scheduler/cancel.h"
#include "scheduler/clients.h"
#include "scheduler/jobinfo.h"
#include "scheduler/logs.h"
#include "scheduler/queue.h"
#include "scheduler/sched.h"
#include "scheduler/server.h"
#include "scheduler/state.h"

#define TEXT_REPLY_MAX 65536

// Text is sent without its '\0'; the client prints exactly length bytes
static int send_text(ClientEntry *c, char *text){
    return client_send(c, MSG_REPLY_TEXT, text, (uint32_t)strlen(text));
}

static int valid_username(char *u){
    size_t n = strlen(u);
    if(n < 1 || n > MAX_USERNAME)
        return 0;
    for(size_t i = 0; i < n; i++){
        unsigned char c = (unsigned char)u[i];
        if(!isalnum(c) && c != '_' && c != '-' && c != '.')
            return 0;
    }
    return 1;
}

static int found_in_path(char *name){
    char *path = getenv("PATH");
    if(!path)
        return 0;
    char *copy = strdup(path);
    if(!copy)
        return 0;
    int found = 0;
    char *save = NULL;
    for(char *dir = strtok_r(copy, ":", &save); dir && !found; dir = strtok_r(NULL, ":", &save)){
        char full[MAX_PATH_LEN * 2];
        snprintf(full, sizeof full, "%s/%s", *dir ? dir : ".", name);
        if(access(full, X_OK) == 0)
            found = 1;
    }
    free(copy);
    return found;
}

// Bare name found in PATH runs by name on the worker; anything else must be readable here (ASSUMPTION: relative to the scheduler's cwd)
static char *check_spec(JobSpec *s, int *is_path_command){
    s->binary[MAX_PATH_LEN - 1] = '\0';
    *is_path_command = 0;

    if(s->cores < 1)                   return "Invalid -cores (must be at least 1).";
    if(s->ram_mb < 1)                  return "Invalid -ram (must be at least 1 MB).";
    if(s->time_sec < 1)                return "Invalid -time (must be at least 1 second).";
    if(s->prio < 1 || s->prio > 3)     return "Invalid -prio (must be 1, 2 or 3).";
    if(s->binary[0] == '\0')           return "No binary given.";

    if(!strchr(s->binary, '/') && found_in_path(s->binary)){
        *is_path_command = 1;
        return NULL;
    }
    struct stat st;
    if(access(s->binary, R_OK) != 0 || stat(s->binary, &st) != 0)
        return "Binary not found or not readable by the scheduler.";
    if(!S_ISREG(st.st_mode))
        return "Binary is not a regular file.";
    return NULL;
}

static void on_submit(ClientEntry *c, MsgHeader *h, void *payload){
    char *user = c->user;
    if(h->length != sizeof(JobSpec)){
        client_reply(c, REPLY_ERROR, 0, "Malformed submit request.");
        return;
    }
    JobSpec *spec = payload;
    int is_cmd;
    char *err = check_spec(spec, &is_cmd);
    if(err){
        log_line("SCHEDULER", "Submit from %s rejected: %s", user, err);
        client_reply(c, REPLY_ERROR, 0, err);
        return;
    }

    if(spec->every_sec > 0){
        if(spec->dep_count > 0){
            client_reply(c, REPLY_ERROR, 0, "-every cannot be combined with -depends-on.");
            return;
        }
        cron_submit(c, spec, is_cmd);
        return;
    }
    if(spec->dep_count > MAX_DEPENDS){
        client_reply(c, REPLY_ERROR, 0, "Too many -depends-on entries.");
        return;
    }

    Job *j = state_new_job(spec, user, is_cmd);
    // reads the whole file, keep it out of the lock
    cache_hash_job(j);

    char text[MAX_REASON] = "";
    int32_t code = REPLY_OK;

    // Id is given only after the queue accepts the job; both under one lock so ids stay in submit order
    pthread_mutex_lock(&cluster_lock);
    int dr = deps_resolve(j, text, sizeof text);
    if(dr == DEPS_ERROR){
        pthread_mutex_unlock(&cluster_lock);
        free(j->dep_ids);
        free(j);
        log_line("SCHEDULER", "Submit from %s rejected: %s", user, text);
        client_reply(c, REPLY_ERROR, 0, text);
        return;
    }
    if(dr == DEPS_READY && jq_try_push(j) < 0){
        pthread_mutex_unlock(&cluster_lock);
        free(j->dep_ids);
        free(j);
        log_line("SCHEDULER", "Submit from %s refused: QUEUE_FULL (%d jobs queued)", user, JOB_QUEUE_CAPACITY);
        client_reply(c, REPLY_QUEUE_FULL, 0, "Job queue is full. Try again later.");
        return;
    }
    if(dr == DEPS_WAIT){
        j->state = WAITING;
    }
    else if(dr == DEPS_FAILED){
        j->state = CANCELLED;
        j->end_time = time(NULL);
        if(j->reason[0] == '\0')
            snprintf(j->reason, sizeof j->reason, "%s", text);
    }
    state_add_job(j);
    uint32_t id = j->id;

    if(dr == DEPS_WAIT){
        deps_describe(j, text, sizeof text);
        code = REPLY_WAITING;
        log_line("SCHEDULER", "Job %u SUBMITTED by %s (%s)", id, user, text);
    }
    else if(dr == DEPS_FAILED){
        snprintf(text, sizeof text, "%s", j->reason);
        code = REPLY_DEP_CANCELLED;
        log_line("SCHEDULER", "Job %u SUBMITTED by %s -> CANCELLED (%s)", id, user, text);
    }
    else{
        snprintf(text, sizeof text, "Job submitted.");
        log_line("SCHEDULER", "Job %u SUBMITTED by %s", id, user);
    }
    pthread_mutex_unlock(&cluster_lock);

    client_reply(c, code, id, text);
    if(dr == DEPS_READY)
        sched_trigger();
}

static void on_nodes(ClientEntry *c){
    char *buf = malloc(TEXT_REPLY_MAX);
    if(!buf)
        return;
    size_t off = 0;

    off += (size_t)snprintf(buf + off, TEXT_REPLY_MAX - off,
        "--- Cluster Status ---\n"
        "%-6s %-10s %-20s %-20s %-18s %s\n",
        "ID", "Status", "Cores (Free/Total)", "RAM (Free/Total)", "GPU (Free/Total)", "Jobs");

    pthread_mutex_lock(&cluster_lock);
    for(WorkerEntry *we = worker_list; we && off < TEXT_REPLY_MAX - 200; we = we->next){
        Worker *w = &we->info;
        char cores[32], ram[32], gpus[32];
        snprintf(cores, sizeof cores, "%u / %u", w->cores_free, w->cores_total);
        snprintf(ram, sizeof ram, "%u / %u", w->ram_free_mb, w->ram_total_mb);
        snprintf(gpus, sizeof gpus, "%u / %u", w->gpus_free, w->gpus_total);
        off += (size_t)snprintf(buf + off, TEXT_REPLY_MAX - off, "%-6u %-10s %-20s %-20s %-18s %u\n",
                                w->id, worker_state_name(w->state), cores, ram, gpus, w->running_jobs);
    }
    pthread_mutex_unlock(&cluster_lock);

    snprintf(buf + off, TEXT_REPLY_MAX - off, "----------------------\n");
    send_text(c, buf);
    free(buf);
}

// ASSUMPTION: any logged-in user may query any job
static void on_status(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(IdReq)){
        send_text(c, "Malformed status request.\n");
        return;
    }
    uint32_t id = ((IdReq *)payload)->id;
    char buf[1024];

    pthread_mutex_lock(&cluster_lock);
    Job *j = state_find_job(id);
    if(!j){
        snprintf(buf, sizeof buf, "[Job %u] No such job.\n", id);
    }else{
        jobinfo_format(j, buf, sizeof buf);
    }
    pthread_mutex_unlock(&cluster_lock);

    send_text(c, buf);
}

static void on_cancel(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(IdReq)){
        client_reply(c, REPLY_ERROR, 0, "Malformed cancel request.");
        return;
    }
    cancel_request(c, ((IdReq *)payload)->id);
}

static void on_logs(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(LogsReq)){
        client_reply(c, REPLY_ERROR, 0, "Malformed logs request.");
        return;
    }
    logs_request(c, (LogsReq *)payload);
}

static void on_logs_stop(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(IdReq)){
        return;
    }
    logs_stop(c, ((IdReq *)payload)->id);
}

static void on_cancel_cron(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(IdReq)){
        client_reply(c, REPLY_ERROR, 0, "Malformed cancel-cron request.");
        return;
    }
    cron_cancel_request(c, ((IdReq *)payload)->id);
}

static void on_migrate(ClientEntry *c, MsgHeader *h, void *payload){
    if(h->length != sizeof(IdReq)){
        client_reply(c, REPLY_ERROR, 0, "Malformed migrate request.");
        return;
    }
    migrate_request(c, ((IdReq *)payload)->id);
}

void client_session(int fd, char *ip, MsgHeader *first, void *payload){
    if(first->length != sizeof(ClientLoginMsg)){
        log_line("SCHEDULER", "Bad login from %s; closing.", ip);
        close(fd);
        return;
    }
    // ASSUMPTION: an invalid login closes the connection; duplicate usernames are allowed
    char user[MAX_USERNAME + 1];
    memcpy(user, ((ClientLoginMsg *)payload)->username, sizeof user);
    user[MAX_USERNAME] = '\0';
    if(!valid_username(user)){
        log_line("SCHEDULER", "Invalid username from %s; closing.", ip);
        close(fd);
        return;
    }
    ClientEntry *c = client_register(fd, user);
    log_line("SCHEDULER", "Client '%s' connected from %s", user, ip);

    for(;;){
        MsgHeader h;
        void *p = NULL;
        if(recv_msg(fd, &h, &p) < 0)
            break;

        switch(h.type){
        case MSG_SUBMIT:     on_submit(c, &h, p);       break;
        case MSG_NODES_REQ:  on_nodes(c);               break;
        case MSG_STATUS_REQ: on_status(c, &h, p);       break;
        case MSG_CANCEL_REQ: on_cancel(c, &h, p);       break;
        case MSG_LOGS_REQ:   on_logs(c, &h, p);         break;
        case MSG_LOGS_STOP:  on_logs_stop(c, &h, p);    break;
        case MSG_CRONS_REQ:  cron_list_request(c);      break;
        case MSG_CANCEL_CRON_REQ: on_cancel_cron(c, &h, p); break;
        case MSG_MIGRATE_REQ: on_migrate(c, &h, p);     break;
        default:
            log_line("SCHEDULER", "Client '%s' sent unexpected message type %u; ignored.", user, h.type);
            client_reply(c, REPLY_ERROR, 0, "Unsupported request.");
        }
        free(p);
    }

    log_line("SCHEDULER", "Client '%s' disconnected", user);
    logs_client_gone(c);        // before unregister, which may free c
    client_unregister(c);
}

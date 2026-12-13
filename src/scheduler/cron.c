#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/cache.h"
#include "common/cron.h"
#include "common/log.h"
#include "common/protocol.h"
#include "scheduler/events.h"
#include "scheduler/queue.h"
#include "scheduler/sched.h"
#include "scheduler/state.h"

#define CRON_TEXT_MAX 65536

// Guards the template list and each templates fields. Never held while taking cluster_lock or sending.
static pthread_mutex_t cron_lock = PTHREAD_MUTEX_INITIALIZER;
static CronTemplate *templates = NULL;      // oldest first so ids are in order
static uint32_t next_cron_id = 1;
static time_t last_look = 0;                // when cron_tick() last scanned the templates
static int look_now = 0;                    // set by cron_submit() so a new templates first copy does not wait

// Templates are never freed (cancel only sets a flag) so a pointer to one stays valid
static CronTemplate *find_template(uint32_t id){
    for(CronTemplate *t = templates; t != NULL; t = t->next){
        if(t->id == id){
            return t;
        }
    }
    return NULL;
}

void cron_submit(ClientEntry *c, JobSpec *spec, int is_path_command){
    if(spec->dep_count > 0){
        client_reply(c, REPLY_ERROR, 0, "-every cannot be combined with -depends-on.");
        return;
    }
    if(spec->every_sec < 1){
        client_reply(c, REPLY_ERROR, 0, "Invalid -every (must be at least 1 second).");
        return;
    }

    CronTemplate *t = calloc(1, sizeof *t);
    if(t == NULL){
        client_reply(c, REPLY_ERROR, 0, "Out of memory.");
        return;
    }
    t->spec = *spec;
    snprintf(t->user, sizeof t->user, "%s", c->user);
    t->binary_is_path_command = is_path_command;
    t->next_run = time(NULL);       // the first copy is due straight away

    pthread_mutex_lock(&cron_lock);
    t->id = next_cron_id++;
    CronTemplate **pp = &templates;
    while(*pp != NULL){
        pp = &(*pp)->next;
    }
    *pp = t;
    uint32_t id = t->id;
    look_now = 1;
    pthread_mutex_unlock(&cron_lock);

    log_line("SCHEDULER", "Cron %u registered by %s: every %u s, %s", id, c->user, spec->every_sec, spec->binary);
    client_reply(c, REPLY_CRON_OK, id, "Cron template registered.");
    sched_trigger();        // do not wait for the next timer tick
}

void cron_list_request(ClientEntry *c){
    char *buf = malloc(CRON_TEXT_MAX);
    if(buf == NULL){
        client_reply(c, REPLY_ERROR, 0, "Out of memory.");
        return;
    }
    size_t off = (size_t)snprintf(buf, CRON_TEXT_MAX,
        "--- Cron Templates ---\n"
        "%-6s %-10s %-6s %-12s %-10s %s\n",
        "ID", "Every (s)", "Runs", "User", "Status", "Command");

    pthread_mutex_lock(&cron_lock);
    int any = 0;
    for(CronTemplate *t = templates; t != NULL && off < CRON_TEXT_MAX - (MAX_PATH_LEN + 100); t = t->next){
        any = 1;
        off += (size_t)snprintf(buf + off, CRON_TEXT_MAX - off, "%-6u %-10u %-6u %-12s %-10s %s\n",
                                t->id, t->spec.every_sec, t->runs, t->user,
                                t->cancelled ? "CANCELLED" : "ACTIVE", t->spec.binary);
    }
    pthread_mutex_unlock(&cron_lock);

    if(!any){
        off += (size_t)snprintf(buf + off, CRON_TEXT_MAX - off, "(no cron templates)\n");
    }
    snprintf(buf + off, CRON_TEXT_MAX - off, "----------------------\n");

    client_send(c, MSG_REPLY_TEXT, buf, (uint32_t)strlen(buf));
    free(buf);
}

// ASSUMPTION: any logged in user may cancel any template
void cron_cancel_request(ClientEntry *c, uint32_t template_id){
    char text[MAX_REASON];

    pthread_mutex_lock(&cron_lock);
    CronTemplate *t = find_template(template_id);
    if(t == NULL){
        pthread_mutex_unlock(&cron_lock);
        snprintf(text, sizeof text, "No such cron template: %u.", template_id);
        client_reply(c, REPLY_ERROR, template_id, text);
        return;
    }
    if(t->cancelled){
        pthread_mutex_unlock(&cron_lock);
        snprintf(text, sizeof text, "Cron template %u is already cancelled.", template_id);
        client_reply(c, REPLY_ERROR, template_id, text);
        return;
    }
    t->cancelled = 1;
    pthread_mutex_unlock(&cron_lock);

    log_line("SCHEDULER", "Cron %u cancelled by %s (no more copies; jobs already created are left alone)", template_id, c->user);
    client_reply(c, REPLY_OK, template_id, "Cron template cancelled.");
}

// What the timer needs to make one copy taken while cron_lock is held
typedef struct{
    CronTemplate *t;
    uint32_t run;
}Due;

int cron_tick(void){
    time_t now = time(NULL);

    // 1. Under cron_lock: find the templates that are due and move their next_run on
    Due *due = NULL;
    int n_due = 0;
    int cap = 0;
    pthread_mutex_lock(&cron_lock);
    // the scheduler calls this before every pass, only look at the templates about once a second
    if(!look_now && now - last_look < CRON_CHECK_INTERVAL){
        pthread_mutex_unlock(&cron_lock);
        return 0;
    }
    look_now = 0;
    last_look = now;
    for(CronTemplate *t = templates; t != NULL; t = t->next){
        if(t->cancelled || now < t->next_run){
            continue;
        }
        if(n_due == cap){
            int new_cap = (cap == 0) ? 4 : cap * 2;
            Due *bigger = realloc(due, sizeof(Due) * (size_t)new_cap);
            if(bigger == NULL){
                break;      // the rest is picked up on the next tick
            }
            due = bigger;
            cap = new_cap;
        }
        due[n_due].t = t;
        due[n_due].run = t->runs + 1;
        n_due++;

        // exact steps of every_sec, if the scheduler fell behind, do not make up the missed copies
        t->next_run += t->spec.every_sec;
        if(t->next_run <= now){
            t->next_run = now + t->spec.every_sec;
        }
    }
    pthread_mutex_unlock(&cron_lock);

    // 2. Without cron_lock: make the jobs 
    int queued = 0;
    for(int i = 0; i < n_due; i++){
        CronTemplate *t = due[i].t;

        Job *j = state_new_job(&t->spec, t->user, t->binary_is_path_command);
        j->spec.every_sec = 0;      // the copy is a normal job
        j->cron_id = t->id;
        j->cron_run = due[i].run;
        cache_hash_job(j);

        pthread_mutex_lock(&cluster_lock);
        if(jq_try_push(j) < 0){
            pthread_mutex_unlock(&cluster_lock);
            free(j);
            log_line("SCHEDULER", "Cron %u skipped run #%u: the job queue is full", t->id, due[i].run);
            event_to_user(t->user, "Cron %u skipped run #%u (the job queue is full).", t->id, due[i].run);
            continue;
        }
        state_add_job(j);
        uint32_t job_id = j->id;
        log_line("SCHEDULER", "Job %u SUBMITTED by %s (cron %u, run #%u)", job_id, t->user, t->id, due[i].run);
        pthread_mutex_unlock(&cluster_lock);

        pthread_mutex_lock(&cron_lock);
        t->runs++;
        pthread_mutex_unlock(&cron_lock);

        event_to_user(t->user, "Cron %u injected Job %u (run #%u).", t->id, job_id, due[i].run);
        queued++;
    }
    free(due);
    return queued;
}
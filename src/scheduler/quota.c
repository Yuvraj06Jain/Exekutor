#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "scheduler/quota.h"
#include "scheduler/state.h"

typedef struct{
    char user[MAX_USERNAME + 1];
    uint64_t cores;         // of RUNNING jobs
    int queued;
}UserTally;

// skips already logged, so they aren't logged again every pass
typedef struct{
    uint32_t job_id;
    uint32_t favored_id;
    int seen;
}SkipLog;

static UserTally *users = NULL;
static int n_users = 0, cap_users = 0;
static uint64_t total_cores = 0;

static Job **order = NULL;
static int n_order = 0;

static SkipLog *skips = NULL;
static int n_skips = 0, cap_skips = 0;

static UserTally *tally(char *user){
    for(int i = 0; i < n_users; i++)
        if(strcmp(users[i].user, user) == 0)
            return &users[i];
    if(n_users == cap_users){
        int cap = cap_users ? cap_users * 2 : 16;
        UserTally *p = realloc(users, sizeof *p * (size_t)cap);
        if(p == NULL)
            return NULL;
        users = p;
        cap_users = cap;
    }
    UserTally *t = &users[n_users++];
    memset(t, 0, sizeof *t);
    strncpy(t->user, user, MAX_USERNAME);
    return t;
}

static int over_quota(UserTally *t){
    return t != NULL && total_cores > 0 && t->cores * 100 > total_cores * QUOTA_PERCENT;
}

void quota_begin(Job **queued, int n){
    n_users = 0;
    total_cores = 0;
    order = queued;
    n_order = n;

    for(WorkerEntry *we = worker_list; we != NULL; we = we->next)
        if(we->info.state != DEAD)
            total_cores += we->info.cores_total;

    for(Job *j = job_list; j != NULL; j = j->next){
        if(j->state != RUNNING)
            continue;
        UserTally *t = tally(j->user);
        if(t)
            t->cores += j->spec.cores;
    }
    for(int i = 0; i < n; i++){
        UserTally *t = tally(queued[i]->user);
        if(t)
            t->queued++;
    }
    for(int i = 0; i < n_skips; i++)
        skips[i].seen = 0;
}

static int already_logged(uint32_t job_id, uint32_t favored_id){
    for(int i = 0; i < n_skips; i++){
        if(skips[i].job_id != job_id)
            continue;
        skips[i].seen = 1;
        if(skips[i].favored_id == favored_id)
            return 1;
        skips[i].favored_id = favored_id;
        return 0;
    }
    if(n_skips == cap_skips){
        int cap = cap_skips ? cap_skips * 2 : 16;
        SkipLog *p = realloc(skips, sizeof *p * (size_t)cap);
        if(p == NULL)
            return 0;
        skips = p;
        cap_skips = cap;
    }
    skips[n_skips].job_id = job_id;
    skips[n_skips].favored_id = favored_id;
    skips[n_skips].seen = 1;
    n_skips++;
    return 0;
}

int quota_skip(Job *j){
    UserTally *mine = tally(j->user);
    if(!over_quota(mine))
        return 0;

    Job *favored = NULL;
    for(int i = 0; i < n_order && favored == NULL; i++){
        Job *k = order[i];
        if(k->state != QUEUED || strcmp(k->user, j->user) == 0)
            continue;
        UserTally *t = tally(k->user);
        if(t != NULL && t->queued > 0 && !over_quota(t))
            favored = k;
    }
    if(favored == NULL)
        return 0;

    if(!already_logged(j->id, favored->id))
        log_line("SCHEDULER", "Skipping Job %u (user %s, quota exceeded) in favor of Job %u (user %s)",
                 j->id, j->user, favored->id, favored->user);
    return 1;
}

void quota_job_started(Job *j){
    UserTally *t = tally(j->user);
    if(t){
        t->cores += j->spec.cores;
        if(t->queued > 0)
            t->queued--;
    }
}

// forget skips that didn't happen this pass
void quota_end(void){
    int k = 0;
    for(int i = 0; i < n_skips; i++)
        if(skips[i].seen)
            skips[k++] = skips[i];
    n_skips = k;
    order = NULL;
    n_order = 0;
}

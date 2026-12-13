#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/cache.h"
#include "common/checkpoint.h"
#include "common/log.h"
#include "common/preempt.h"
#include "common/protocol.h"
#include "scheduler/events.h"
#include "scheduler/pass.h"
#include "scheduler/queue.h"
#include "scheduler/quota.h"
#include "scheduler/state.h"

typedef struct{
    Job *job;
    int eff_prio;
}Candidate;

typedef struct{
    WorkerEntry *worker;
    JobAssignMsg msg;
    void *ckpt;             // MSG_CHECKPOINT_RESTORE payload, NULL if none
    uint32_t ckpt_len;
}Assignment;

// Every 10 s in the queue improves priority by 1, never below 1 (ASSUMPTION: counted from when it last entered the queue)
static int effective_prio(Job *j, time_t now){
    long waited = (long)(now - j->queued_since);
    if(waited < 0)
        waited = 0;
    long p = (long)j->spec.prio - waited / AGING_INTERVAL;
    return (p < 1) ? 1 : (int)p;
}

// Lower job id = older submission (submit_time only has 1 s resolution); a re-queued job keeps its place
static int cmp_candidates(const void *a, const void *b){
    const Candidate *x = a, *y = b;
    if(x->eff_prio != y->eff_prio)
        return (x->eff_prio < y->eff_prio) ? -1 : 1;
    if(x->job->id != y->job->id)
        return (x->job->id < y->job->id) ? -1 : 1;
    return 0;
}

// room kept for prio 1 jobs whose victims are still being killed
static void reserved_on(WorkerEntry *we, Job *j, Job **pending, int np, uint64_t r[3]){
    r[0] = r[1] = r[2] = 0;
    for(int i = 0; i < np; i++){
        Job *p = pending[i];
        if(p == j || p->state != QUEUED || p->preempt_worker != we->info.id)
            continue;
        r[0] += p->spec.cores;
        r[1] += p->spec.ram_mb;
        r[2] += p->spec.gpus;
    }
}

static int worker_fits(WorkerEntry *we, Job *j, Job **pending, int np){
    Worker *w = &we->info;
    if(w->state != ALIVE)
        return 0;
    uint64_t r[3];
    reserved_on(we, j, pending, np, r);
    return w->cores_free >= j->spec.cores + r[0]
        && w->ram_free_mb >= j->spec.ram_mb + r[1]
        && w->gpus_free >= j->spec.gpus + r[2];
}

static int is_idle(WorkerEntry *we){
    return we->info.running_jobs == 0;
}

static int has_cached(WorkerEntry *we, Job *j){
    return j->hash[0] != '\0' && cache_worker_has(&we->info, j->hash);
}

// idle > cached > lower CPU > fewer jobs
static int better(WorkerEntry *a, WorkerEntry *b, Job *j){
    if(is_idle(a) != is_idle(b))
        return is_idle(a);
    if(has_cached(a, j) != has_cached(b, j))
        return has_cached(a, j);
    if(a->info.cpu_load_pct != b->info.cpu_load_pct)
        return a->info.cpu_load_pct < b->info.cpu_load_pct;
    return a->info.running_jobs < b->info.running_jobs;
}

// Best qualifying worker other than avoid; *runner_up is the next best one, NULL if only one qualifies
// ASSUMPTION: on a full tie the worker that registered first wins
static WorkerEntry *choose_worker(Job *j, Job **pending, int np, uint32_t avoid, WorkerEntry **runner_up){
    WorkerEntry *best = NULL;
    WorkerEntry *second = NULL;
    for(WorkerEntry *we = worker_list; we != NULL; we = we->next){
        if(we->info.id == avoid || !worker_fits(we, j, pending, np))
            continue;
        if(best == NULL || better(we, best, j)){
            second = best;
            best = we;
        }
        else if(second == NULL || better(we, second, j)){
            second = we;
        }
    }
    *runner_up = second;
    return best;
}

// Why best was picked, e.g. "chosen over 1001: CPU 8% vs 61%"
static void choice_reason(WorkerEntry *best, WorkerEntry *other, Job *j, char *buf, size_t n){
    if(other == NULL){
        snprintf(buf, n, "only qualifying worker");
        return;
    }
    Worker *a = &best->info;
    Worker *b = &other->info;
    if(is_idle(best) != is_idle(other))
        snprintf(buf, n, "chosen over %u: idle vs busy", b->id);
    else if(has_cached(best, j) != has_cached(other, j))
        snprintf(buf, n, "chosen over %u: binary cached vs not cached, both %s",
                 b->id, is_idle(best) ? "idle" : "busy");
    else if(a->cpu_load_pct != b->cpu_load_pct)
        snprintf(buf, n, "chosen over %u: CPU %u%% vs %u%%", b->id, a->cpu_load_pct, b->cpu_load_pct);
    else if(a->running_jobs != b->running_jobs)
        snprintf(buf, n, "chosen over %u: CPU %u%% on both, %u vs %u running jobs",
                 b->id, a->cpu_load_pct, a->running_jobs, b->running_jobs);
    else
        snprintf(buf, n, "chosen over %u: CPU %u%% and %u running jobs on both, registered first",
                 b->id, a->cpu_load_pct, a->running_jobs);
}

// Reserve resources now so later jobs in this pass see the reduced capacity (ASSUMPTION: RUNNING from assignment)
static void start_job(Job *j, WorkerEntry *we, Assignment *a){
    Worker *w = &we->info;
    w->cores_free  -= j->spec.cores;
    w->ram_free_mb -= j->spec.ram_mb;
    w->gpus_free   -= j->spec.gpus;
    w->running_jobs++;

    jq_remove(j);
    j->state = RUNNING;
    j->worker_id = w->id;
    j->start_time = time(NULL);
    j->attempts++;
    j->preempt_worker = 0;
    j->migrated_from = 0;
    quota_job_started(j);

    memset(a, 0, sizeof *a);
    a->worker = we;
    a->ckpt = checkpoint_restore_msg(j, &a->ckpt_len);
    if(a->ckpt == NULL && j->ckpt_data != NULL)
        log_line("SCHEDULER", "Job %u: out of memory, it starts without its checkpoint", j->id);
    a->msg.job_id = j->id;
    a->msg.cores = j->spec.cores;
    a->msg.ram_mb = j->spec.ram_mb;
    a->msg.time_sec = j->spec.time_sec;
    a->msg.gpus = j->spec.gpus;
    strncpy(a->msg.name, j->spec.binary, MAX_PATH_LEN - 1);
    if(j->binary_is_path_command){
        a->msg.flags = ASSIGN_PATH_COMMAND;
    }
    else if(j->hash[0] != '\0'){
        a->msg.flags = ASSIGN_CACHED_BINARY;
        memcpy(a->msg.hash, j->hash, HASH_STR_LEN);
    }

    log_line("SCHEDULER", "Job %u QUEUED -> RUNNING on Worker %u", j->id, w->id);
}

static void log_choice(SchedulerAlgo algo, Candidate *c, WorkerEntry *we, char *why){
    Job *j = c->job;
    if(algo == ALGO_PRIORITY)
        log_line("SCHEDULER", "Job %u (prio %u, effective %d) -> Worker %u (%s)",
                 j->id, j->spec.prio, c->eff_prio, we->info.id, why);
    else
        log_line("SCHEDULER", "Job %u -> Worker %u (%s)", j->id, we->info.id, why);
}

void sched_pass(SchedulerAlgo algo){
    pthread_mutex_lock(&cluster_lock);

    // Every queue push happens under cluster_lock, so the count can't change before the snapshot
    int n = jq_count();
    if(n == 0){
        pthread_mutex_unlock(&cluster_lock);
        return;
    }
    int n_running = 0;
    for(Job *r = job_list; r != NULL; r = r->next)
        if(r->state == RUNNING)
            n_running++;

    Job **jobs = malloc(sizeof(Job *) * (size_t)n);
    Job **order = malloc(sizeof(Job *) * (size_t)n);
    Job **pending = malloc(sizeof(Job *) * (size_t)n);
    Candidate *cand = malloc(sizeof(Candidate) * (size_t)n);
    Assignment *assign = malloc(sizeof(Assignment) * (size_t)n);
    PreemptKill *kills = malloc(sizeof(PreemptKill) * (size_t)(n_running + 1));
    if(!jobs || !order || !pending || !cand || !assign || !kills){
        pthread_mutex_unlock(&cluster_lock);
        free(jobs); free(order); free(pending); free(cand); free(assign); free(kills);
        log_line("SCHEDULER", "Out of memory in scheduling pass; retrying later.");
        return;
    }
    n = jq_snapshot(jobs, n);

    static time_t last_pass = 0;
    time_t now = time(NULL);
    int nc = 0;
    for(int i = 0; i < n; i++){
        if(jobs[i]->state != QUEUED)
            continue;
        cand[nc].job = jobs[i];
        cand[nc].eff_prio = (algo == ALGO_PRIORITY) ? effective_prio(jobs[i], now) : 0;
        // log only when the priority improved since the previous pass
        if(algo == ALGO_PRIORITY && last_pass != 0 && cand[nc].eff_prio < effective_prio(jobs[i], last_pass))
            log_line("SCHEDULER", "Job %u aged: priority %d -> %d (queued %lds)", jobs[i]->id,
                     effective_prio(jobs[i], last_pass), cand[nc].eff_prio, (long)(now - jobs[i]->queued_since));
        nc++;
    }
    last_pass = now;
    qsort(cand, (size_t)nc, sizeof *cand, cmp_candidates);

    int np = 0;
    for(int i = 0; i < nc; i++){
        order[i] = cand[i].job;
        if(cand[i].job->preempt_worker != 0)
            pending[np++] = cand[i].job;
    }
    quota_begin(order, nc);

    EventList ev = EVENT_LIST_INIT;
    int n_assign = 0;
    int n_kill = 0;
    for(int i = 0; i < nc; i++){
        Job *j = cand[i].job;

        // step 1
        if(preempt_on_hold(j))
            continue;

        // step 2
        if(quota_skip(j))
            continue;

        // steps 3 and 4, a migrated job goes back to the worker it left only if nothing else qualifies
        WorkerEntry *other;
        WorkerEntry *we = choose_worker(j, pending, np, j->migrated_from, &other);
        if(we == NULL && j->migrated_from != 0)
            we = choose_worker(j, pending, np, 0, &other);
        if(we){
            char why[224];
            choice_reason(we, other, j, why, sizeof why);
            if(j->migrated_from != 0){
                size_t len = strlen(why);
                snprintf(why + len, sizeof why - len, "; migrated off Worker %u%s", j->migrated_from,
                         we->info.id == j->migrated_from ? ", no other worker qualifies" : "");
            }
            log_choice(algo, &cand[i], we, why);
            start_job(j, we, &assign[n_assign++]);
            continue;
        }

        // step 5a
        int k = preempt_try(j, kills + n_kill, n_running - n_kill);
        if(k > 0){
            for(int x = n_kill; x < n_kill + k; x++){
                Job *v = state_find_job(kills[x].job_id);
                if(v != NULL)
                    event_list_add(&ev, v->user, "Job %u is being preempted for priority 1 Job %u; it will be re-queued.",
                                   v->id, j->id);
            }
            event_list_add(&ev, j->user, "Job %u: preempting %d job(s) on Worker %u to make room.",
                           j->id, k, kills[n_kill].worker->info.id);
            n_kill += k;
        }

        // No match: FIFO never skips the oldest job, PRIORITY tries the next one
        if(algo == ALGO_FIFO)
            break;
    }
    quota_end();

    // sent after unlocking so status/nodes never wait on network I/O
    pthread_mutex_unlock(&cluster_lock);

    event_list_send(&ev);

    for(int i = 0; i < n_kill; i++){
        JobCancelMsg m = { kills[i].job_id };
        if(worker_send(kills[i].worker, MSG_JOB_PREEMPT, &m, sizeof m) < 0)
            log_line("SCHEDULER", "Could not send preempt for Job %u to Worker %u (connection lost).",
                     kills[i].job_id, kills[i].worker->info.id);
    }

    // checkpoint, then binary, then the assign
    for(int i = 0; i < n_assign; i++){
        Assignment *a = &assign[i];
        int rc = 0;
        if(a->ckpt != NULL){
            CheckpointMsg *c = a->ckpt;
            rc = worker_send(a->worker, MSG_CHECKPOINT_RESTORE, a->ckpt, a->ckpt_len);
            if(rc == 0)
                log_line("SCHEDULER", "Job %u: sent checkpoint #%u (%u bytes) -> Worker %u",
                         c->job_id, c->seq, c->size, a->worker->info.id);
            free(a->ckpt);
        }
        if(rc < 0 || cache_send_binary(a->worker, &a->msg) < 0
           || worker_send(a->worker, MSG_JOB_ASSIGN, &a->msg, sizeof a->msg) < 0)
            log_line("SCHEDULER", "Could not send Job %u to Worker %u (connection lost).",
                     a->msg.job_id, a->worker->info.id);
    }

    free(jobs);
    free(order);
    free(pending);
    free(cand);
    free(assign);
    free(kills);
}

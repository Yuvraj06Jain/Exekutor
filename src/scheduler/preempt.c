#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/log.h"
#include "common/preempt.h"
#include "scheduler/queue.h"

// only lower priority jobs, otherwise two prio 1 preemptible jobs keep killing each other
static int is_victim(Job *v, Job *j, uint32_t worker_id){
    return v->state == RUNNING && v->worker_id == worker_id && v->spec.preemptible
        && v->spec.prio > j->spec.prio
        && v->preempted_for == 0 && v->cancelled_by[0] == '\0' && !v->migrating;
}

// lowest priority first, newest first
static int cmp_victims(const void *a, const void *b){
    Job *x = *(Job *const *)a;
    Job *y = *(Job *const *)b;
    if(x->spec.prio != y->spec.prio)
        return (x->spec.prio > y->spec.prio) ? -1 : 1;
    if(x->id != y->id)
        return (x->id > y->id) ? -1 : 1;
    return 0;
}

static int victims_in_flight(uint32_t job_id){
    for(Job *v = job_list; v != NULL; v = v->next)
        if(v->state == RUNNING && v->preempted_for == job_id)
            return 1;
    return 0;
}

// how many of buf must die to fit j on we, 0 if that's not enough
static int plan_worker(WorkerEntry *we, Job *j, Job **buf){
    Worker *w = &we->info;
    int n = 0;
    for(Job *v = job_list; v != NULL; v = v->next)
        if(is_victim(v, j, w->id))
            buf[n++] = v;
    qsort(buf, (size_t)n, sizeof *buf, cmp_victims);

    uint64_t cores = w->cores_free, ram = w->ram_free_mb, gpus = w->gpus_free;
    int used = 0;
    while(cores < j->spec.cores || ram < j->spec.ram_mb || gpus < j->spec.gpus){
        if(used == n)
            return 0;
        cores += buf[used]->spec.cores;
        ram += buf[used]->spec.ram_mb;
        gpus += buf[used]->spec.gpus;
        used++;
    }
    return used;
}

int preempt_on_hold(Job *j){
    if(j->preempted_for == 0)
        return 0;
    Job *p = state_find_job(j->preempted_for);
    if(p != NULL && p->state == QUEUED)
        return 1;
    log_line("SCHEDULER", "Job %u released (Job %u it was preempted for is no longer queued)", j->id, j->preempted_for);
    j->preempted_for = 0;
    return 0;
}

int preempt_try(Job *j, PreemptKill *kills, int max){
    if(j->spec.prio != 1 || max <= 0)
        return 0;
    // kills already sent, wait for them
    if(j->preempt_worker != 0){
        if(victims_in_flight(j->id))
            return 0;
        j->preempt_worker = 0;
    }

    int running = 0;
    for(Job *v = job_list; v != NULL; v = v->next)
        if(v->state == RUNNING)
            running++;
    if(running == 0)
        return 0;
    Job **buf = malloc(sizeof(Job *) * (size_t)running);
    if(buf == NULL)
        return 0;

    // worker needing the fewest kills
    WorkerEntry *best = NULL;
    int best_n = 0;
    for(WorkerEntry *we = worker_list; we != NULL; we = we->next){
        if(we->info.state != ALIVE)
            continue;
        int n = plan_worker(we, j, buf);
        if(n > 0 && n <= max && (best == NULL || n < best_n)){
            best = we;
            best_n = n;
        }
    }
    if(best == NULL){
        free(buf);
        return 0;
    }

    plan_worker(best, j, buf);
    log_line("SCHEDULER", "Job %u (prio 1) fits nowhere; preempting %d job(s) on Worker %u",
             j->id, best_n, best->info.id);
    for(int i = 0; i < best_n; i++){
        Job *v = buf[i];
        v->preempted_for = j->id;
        kills[i].worker = best;
        kills[i].job_id = v->id;
        log_line("SCHEDULER", "Job %u (prio %u, %s) preempted on Worker %u to make room for Job %u",
                 v->id, v->spec.prio, v->user, best->info.id, j->id);
    }
    j->preempt_worker = best->info.id;
    free(buf);
    return best_n;
}

// caller frees its resources first
void preempt_victim_stopped(Job *victim){
    victim->state = QUEUED;
    victim->worker_id = 0;
    victim->queued_since = time(NULL);
    if(victim->attempts > 0)
        victim->attempts--;
    victim->rss_kb = 0;
    victim->peak_rss_kb = 0;
    victim->page_faults = 0;
    victim->cpu_ms = 0;
    victim->reason[0] = '\0';
    jq_push_forced(victim);
    log_line("SCHEDULER", "Job %u RUNNING -> QUEUED (preempted for Job %u, attempt not counted; held until it starts)",
             victim->id, victim->preempted_for);
}

void preempt_release_holds(uint32_t job_id){
    for(Job *v = job_list; v != NULL; v = v->next){
        if(v->state == QUEUED && v->preempted_for == job_id){
            v->preempted_for = 0;
            log_line("SCHEDULER", "Job %u released (Job %u it was preempted for has ended)", v->id, job_id);
        }
        if(v->id == job_id)
            v->preempt_worker = 0;
    }
}

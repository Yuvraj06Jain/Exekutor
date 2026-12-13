#include <errno.h>
#include <pthread.h>
#include <time.h>

#include "common/cron.h"
#include "common/log.h"
#include "scheduler/health.h"
#include "scheduler/pass.h"
#include "scheduler/sched.h"

static pthread_mutex_t wake_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake_cond;
static int pending = 0;
static SchedulerAlgo sched_algo;

void sched_trigger(void){
    pthread_mutex_lock(&wake_lock);
    pending = 1;
    pthread_cond_signal(&wake_cond);
    pthread_mutex_unlock(&wake_lock);
}

static void *sched_thread(void *arg){
    (void)arg;
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);

    for(;;){
        deadline.tv_sec += 1;

        pthread_mutex_lock(&wake_lock);
        // Loop guards against spurious wakeups; the timeout gives the once-per-second pass
        while(!pending){
            int rc = pthread_cond_timedwait(&wake_cond, &wake_lock, &deadline);
            if(rc == ETIMEDOUT)
                break;
        }
        pending = 0;
        pthread_mutex_unlock(&wake_lock);

        // Next deadline is 1 s after this pass starts, so passes happen at least once per second
        clock_gettime(CLOCK_MONOTONIC, &deadline);

        health_check();
        cron_tick();
        sched_pass(sched_algo);
    }
    return NULL;
}

int sched_start(SchedulerAlgo algo){
    sched_algo = algo;

    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    // Deadlines on CLOCK_MONOTONIC (Linux), so changing the system time can't skew the 1 s tick
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&wake_cond, &ca);
    pthread_condattr_destroy(&ca);

    pthread_t t;
    if(pthread_create(&t, NULL, sched_thread, NULL) != 0)
        return -1;
    pthread_detach(t);
    return 0;
}

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "common/log.h"
#include "scheduler/queue.h"

// Array of Job* with its own lock; lock order is cluster_lock -> jq_lock
static pthread_mutex_t jq_lock = PTHREAD_MUTEX_INITIALIZER;
static Job **items = NULL;
static int count = 0;
static int alloc = 0;

void jq_init(void){
    items = malloc(sizeof(Job *) * JOB_QUEUE_CAPACITY);
    if(!items){
        log_line("SCHEDULER", "Out of memory allocating the job queue.");
        exit(1);
    }
    alloc = JOB_QUEUE_CAPACITY;
    count = 0;
}

int jq_try_push(Job *j){
    pthread_mutex_lock(&jq_lock);
    if(count >= JOB_QUEUE_CAPACITY){
        pthread_mutex_unlock(&jq_lock);
        return -1;
    }
    items[count++] = j;
    pthread_mutex_unlock(&jq_lock);
    return 0;
}

void jq_push_forced(Job *j){
    pthread_mutex_lock(&jq_lock);

    // Re-queued jobs must never be dropped, so grow past the capacity (out of memory is fatal)
    if(count >= alloc){
        Job **bigger = realloc(items, sizeof(Job *) * (size_t)alloc * 2);
        if(!bigger){
            pthread_mutex_unlock(&jq_lock);
            log_line("SCHEDULER", "Out of memory re-queueing Job %u.", j->id);
            exit(1);
        }
        items = bigger;
        alloc *= 2;
    }
    items[count++] = j;
    pthread_mutex_unlock(&jq_lock);
}

int jq_remove(Job *j){
    pthread_mutex_lock(&jq_lock);
    for(int i = 0; i < count; i++){
        if(items[i] == j){
            memmove(&items[i], &items[i + 1], sizeof(Job *) * (size_t)(count - i - 1));
            count--;
            pthread_mutex_unlock(&jq_lock);
            return 0;
        }
    }
    pthread_mutex_unlock(&jq_lock);
    return -1;
}

int jq_snapshot(Job **out, int max){
    pthread_mutex_lock(&jq_lock);
    int n = (count < max) ? count : max;
    memcpy(out, items, sizeof(Job *) * (size_t)n);
    pthread_mutex_unlock(&jq_lock);
    return n;
}

int jq_count(void){
    pthread_mutex_lock(&jq_lock);
    int n = count;
    pthread_mutex_unlock(&jq_lock);
    return n;
}

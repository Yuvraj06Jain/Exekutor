#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common/log.h"
#include "common/net.h"
#include "common/protocol.h"
#include "common/types.h"
#include "worker/binary_cache.h"
#include "worker/heartbeat.h"
#include "worker/job.h"
#include "worker/loop.h"

#define LOOP_TICK_MS 100            //loop check interval

static volatile sig_atomic_t stop_signals = 0;      //1st ctrl c drains, 2nd forces a quit
static int draining = 0;

static void on_stop_signal(int sig){
    (void)sig;
    stop_signals++;
}

//let poll() return on signals so worker can check stop flag
void loop_install_signal_handlers(void){
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

int loop_stop_requested(void){
    return stop_signals > 0;
}

int loop_draining(void){
    return draining;
}

long long now_ms(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

//stops taking new work, scheduler stops assigning once it gets MSG_WORKER_DRAIN
static int start_drain(int sock, char *tag){
    if(draining) return 0;
    draining = 1;
    log_line(tag, "Draining: waiting for %u running job(s) to finish. Press Ctrl+C again to force quit.", jobs_running());
    return send_msg(sock, MSG_WORKER_DRAIN, NULL, 0);
}

//stores a prog sent by scheduler then starts the jobs waiting for it
static int on_binary(int sock, uint32_t worker_id, char *tag, uint32_t len, void *payload){
    BinaryDataMsg *b = payload;
    int evicted = 0;

    if(bcache_store(tag, len, payload, jobs_using_hash, &evicted) < 0){
        if(len >= sizeof(BinaryDataMsg)) return job_binary_failed(sock, worker_id, tag, b->job_id);
        return 0;
    }
    if(evicted > 0 && bcache_send_inventory(sock, tag) < 0) return -1;
    return job_binary_arrived(sock, worker_id, tag, b->job_id, b->hash);
}

//returns -1 if scheduler connection breaks while replying
static int handle_message(int sock, uint32_t worker_id, char *tag, MsgHeader *h, void *payload){
    if(h->type == MSG_JOB_ASSIGN && h->length == sizeof(JobAssignMsg)) return job_start(sock, worker_id, tag, payload);

    if(h->type == MSG_JOB_CANCEL && h->length == sizeof(JobCancelMsg)){
        job_cancel(tag, ((JobCancelMsg *)payload)->job_id);
        return 0;
    }

    if(h->type == MSG_JOB_PREEMPT && h->length == sizeof(JobCancelMsg)){
        job_preempt(tag, ((JobCancelMsg *)payload)->job_id);
        return 0;
    }

    if(h->type == MSG_JOB_MIGRATE && h->length == sizeof(JobCancelMsg)){
        job_migrate(tag, ((JobCancelMsg *)payload)->job_id);
        return 0;
    }

    if(h->type == MSG_CHECKPOINT_RESTORE){
        job_checkpoint_restore(tag, payload, h->length);
        return 0;
    }

    if(h->type == MSG_BINARY_DATA) return on_binary(sock, worker_id, tag, h->length, payload);

    log_line(tag, "Ignoring message type %u (length %u)", h->type, h->length);
    return 0;
}

//reads commands from worker terminal, returns -1 if the scheduler connection breaks
static int handle_stdin(int sock, char *tag, struct pollfd *pfd){
    char text[256];
    ssize_t n = read(STDIN_FILENO, text, sizeof text - 1);
    if(n < 0 && errno == EINTR) return 0;
    if(n <= 0){
        pfd->fd = -1;           //disable stdin polling after eof
        return 0;
    }
    text[n] = '\0';

    char *save = NULL;
    for(char *line = strtok_r(text, "\n", &save); line != NULL; line = strtok_r(NULL, "\n", &save)){
        size_t len = strlen(line);
        while(len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = '\0';
        if(len == 0) continue;

        if(strcmp(line, "drain") == 0){
            if(start_drain(sock, tag) < 0) return -1;
        }
        else log_line(tag, "Unknown command '%s'. Available: drain", line);
    }
    return 0;
}

//poll loop handles socket writes and all periodic work
int run_loop(int sock, uint32_t worker_id, char *tag){
    log_line(tag, "Heartbeat active. Waiting for jobs...");

    struct pollfd fds[2] = { { sock, POLLIN, 0 }, { STDIN_FILENO, POLLIN, 0 } };
    long long next_heartbeat = now_ms();                //send first heartbeat immediately

    for(;;){
        if(stop_signals >= 2) return LOOP_STOP;
        if(stop_signals == 1 && start_drain(sock, tag) < 0){
            log_line(tag, "Lost connection to the scheduler.");
            return LOOP_LOST;
        }

        if(poll(fds, 2, LOOP_TICK_MS) < 0){
            if(errno == EINTR) continue;
            log_line(tag, "Error: poll failed.");
            return LOOP_LOST;
        }

        if(fds[1].revents && handle_stdin(sock, tag, &fds[1]) < 0){
            log_line(tag, "Lost connection to the scheduler.");
            return LOOP_LOST;
        }

        if(fds[0].revents){
            MsgHeader h;
            void *payload = NULL;
            if(recv_msg(sock, &h, &payload) < 0){
                log_line(tag, "Lost connection to the scheduler.");
                return LOOP_LOST;
            }
            int rc = handle_message(sock, worker_id, tag, &h, payload);
            free(payload);
            if(rc < 0){
                log_line(tag, "Lost connection to the scheduler.");
                return LOOP_LOST;
            }
        }

        if(jobs_tick(sock, worker_id, tag) < 0){ 
            log_line(tag, "Lost connection to the scheduler.");
            return LOOP_LOST;
        }

        if(draining && jobs_running() == 0) return LOOP_DRAINED;

        if(now_ms() >= next_heartbeat){
            if(heartbeat_send(sock, worker_id) < 0){
                log_line(tag, "Lost connection to the scheduler.");
                return LOOP_LOST;
            }
            next_heartbeat += HEARTBEAT_INTERVAL * 1000;
        }
    }
}
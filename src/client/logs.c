#include <stdio.h>
#include <string.h>
#include <signal.h>

#include "client.h"
#include "common/net.h"
#include "common/protocol.h"

static volatile sig_atomic_t interrupted = 0;
 
 static void on_sigint(int sig){
    (void)sig;
    interrupted = 1;
}

// no SA_RESTART so poll() returns EINTR when Ctrl+C is pressed
static void signals_on(void){
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    interrupted = 0;
}

static void signals_off(void){
    signal(SIGINT, SIG_DFL);
}

static void usage(void){
    printf("Usage: logs <job_id> [-f]\n");
}

static int state_is_final(uint32_t s){
    return s == COMPLETED || s == FAILED || s == CANCELLED || s == FAILED_PERMANENT;
}

// back to idle, forget the logs request
void logs_finish(Client *c){
    c->pending = PENDING_NONE;
    c->log_follow = 0;
    c->log_stopping = 0;
    c->log_line_open = 0;
    signals_off();
}

// logs <job_id> [-f]
int cmd_logs(Client *c, char **args, int n){
    LogsReq req;

    if(n == 3 && strcmp(args[2], "-f") == 0)
        req.follow = 1;
    else if (n == 2) req.follow = 0;
    else{
        usage();
        return CMD_OK;
    }

    if(parse_uint(args[1], &req.job_id) < 0){
        usage();
        return CMD_OK;
    }

    if(send_msg(c->sock, MSG_LOGS_REQ, &req, sizeof req) < 0)
        return CMD_LOST;

    c->pending = PENDING_LOGS;
    c->log_job = req.job_id;
    c->log_follow = (int)req.follow;
    c->log_stopping = 0;
    c->log_line_open = 0;
    if(req.follow) signals_on();
    return CMD_OK;
}

void logs_handle_data(Client *c, void *payload, uint32_t len){
    JobOutputMsg m;
    if(len < sizeof m)
        return;
    memcpy(&m, payload, sizeof m);

    if(c->pending != PENDING_LOGS || m.job_id != c->log_job || c->log_stopping)
        return;

    uint32_t have = len - (uint32_t)sizeof m;
    uint32_t n = m.len < have ? m.len : have;
    if(n == 0)
        return;

    char *text = (char *)payload + sizeof m;
    fwrite(text, 1, n, stdout);
    fflush(stdout);
    c->log_line_open = (text[n - 1] != '\n');
}

void logs_handle_end(Client *c, void *payload, uint32_t len){
    LogsEnd e;
    if(len < sizeof e)
        return;
    memcpy(&e, payload, sizeof e);

    if(c->pending != PENDING_LOGS || e.job_id != c->log_job)
        return;

    if(c->log_line_open)
        putchar('\n');

    // footer only when a followed job really ended not when we stopped it
    if(c->log_follow && !c->log_stopping && state_is_final(e.state))
        printf("-- Job %u finished --\n", e.job_id);

    logs_finish(c);
}

// 1 while a logs -f is running and not stopped
int logs_following(Client *c){
    return c->pending == PENDING_LOGS && c->log_follow && !c->log_stopping;
}

// called every loop turn, on Ctrl+C sends LOGS_STOP once and -1 = send failed (connection lost)
int logs_check_interrupt(Client *c){
    if(!interrupted)
        return 0;
    interrupted = 0;

    if(!logs_following(c))
        return 0;

    IdReq req;
    req.id = c->log_job;
    c->log_stopping = 1;
    printf("\n");
    return send_msg(c->sock, MSG_LOGS_STOP, &req, sizeof req);
}
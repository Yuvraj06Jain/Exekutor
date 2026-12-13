#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "client.h"
#include "common/net.h"
#include "common/protocol.h"

#define MAX_WORDS 32

// digits only
int parse_uint(char *s, uint32_t *out){
    if(s[0] < '0' || s[0] > '9')
        return -1;

    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);

    if(errno != 0 || *end != '\0' || v > 0xFFFFFFFFul)
        return -1;

    *out = (uint32_t)v;
    return 0;
}

// splits line in place on spaces, returns the word count
static int split_words(char *line, char **words, int max){
    int n = 0;
    char *p = line;

    while(*p != '\0' && n < max){
        while(*p == ' ' || *p == '\t')
            p++;
        if(*p == '\0')
            break;

        words[n++] = p;
        while(*p != '\0' && *p != ' ' && *p != '\t')
            p++;
        if(*p != '\0')
            *p++ = '\0';
    }
    return n;
}

static void print_help(void){
    printf("Commands:\n");
    printf("  nodes                      list every worker\n");
    printf("  submit <binary> <flags>    submit a job\n");
    printf("      -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n");
    printf("      [-depends-on 1,2,g3] [-group <n>] [-preemptible] [-every <sec>]\n");
    printf("  status <job_id>            state of a job\n");
    printf("  logs <job_id> [-f]         job output (-f follows, Ctrl+C stops)\n");
    printf("  cancel <job_id>            cancel a job\n");
    printf("  migrate <job_id>           move a running job to another worker (resumes from its checkpoint)\n");
    printf("  crons                      list recurring (cron) templates\n");
    printf("  cancel-cron <id>           stop a cron template\n");
    printf("  help                       show this text\n");
    printf("  quit                       leave the client\n");
}

// sends a request and remembers which answer we are waiting for
static int send_request(Client *c, uint32_t type, void *payload, uint32_t len, Pending wait_for){
    if(send_msg(c->sock, type, payload, len) < 0)
        return CMD_LOST;

    c->pending = wait_for;
    return CMD_OK;
}

int run_command(Client *c, char *line){
    char *w[MAX_WORDS];
    int n = split_words(line, w, MAX_WORDS);

    if(n == 0)
        return CMD_OK;

    char *cmd = w[0];

    if(strcmp(cmd, "help") == 0){
        print_help();
        return CMD_OK;
    }

    if(strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0)
        return CMD_QUIT;

    if(strcmp(cmd, "nodes") == 0){
        if(n != 1){
            printf("Usage: nodes\n");
            return CMD_OK;
        }
        return send_request(c, MSG_NODES_REQ, NULL, 0, PENDING_NODES);
    }

    if(strcmp(cmd, "status") == 0){
        IdReq req;
        if(n != 2 || parse_uint(w[1], &req.id) < 0){
            printf("Usage: status <job_id>\n");
            return CMD_OK;
        }
        return send_request(c, MSG_STATUS_REQ, &req, sizeof req, PENDING_STATUS);
    }

    if(strcmp(cmd, "submit") == 0)
        return cmd_submit(c, w, n);

    if(strcmp(cmd, "cancel") == 0){
       IdReq req;
        if(n != 2 || parse_uint(w[1], &req.id) < 0){
            printf("Usage: cancel <job_id>\n");
            return CMD_OK;
         }
        c->cancel_job = req.id;
        return send_request(c, MSG_CANCEL_REQ, &req, sizeof req, PENDING_CANCEL);
    }

    if(strcmp(cmd, "logs") == 0) return cmd_logs(c, w, n);

    if(strcmp(cmd, "crons") == 0){
        if(n != 1){
            printf("Usage: crons\n");
            return CMD_OK;
        }
        return send_request(c, MSG_CRONS_REQ, NULL, 0, PENDING_CRONS);
    }

    if(strcmp(cmd, "cancel-cron") == 0){
        IdReq req;
        if(n != 2 || parse_uint(w[1], &req.id) < 0){
            printf("Usage: cancel-cron <template_id>\n");
            return CMD_OK;
        }
        c->cancel_cron = req.id;
        return send_request(c, MSG_CANCEL_CRON_REQ, &req, sizeof req, PENDING_CANCEL_CRON);
    }

    if(strcmp(cmd, "migrate") == 0){
        IdReq req;
        if(n != 2 || parse_uint(w[1], &req.id) < 0){
            printf("Usage: migrate <job_id>\n");
            return CMD_OK;
        }
        return send_request(c, MSG_MIGRATE_REQ, &req, sizeof req, PENDING_MIGRATE);
    }

    printf("Unknown command '%s'. Type help.\n", cmd);
    return CMD_OK;
}
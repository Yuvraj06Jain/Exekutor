#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "client.h"
#include "common/net.h"
#include "common/protocol.h"

static void print_text(char *data, uint32_t len, int prompt_on_screen){
    if(prompt_on_screen && isatty(STDOUT_FILENO))
        printf("\r\033[K");

    fwrite(data, 1, len, stdout);
    if(len == 0 || data[len - 1] != '\n')
        putchar('\n');
    fflush(stdout);
}

static void handle_reply(Client *c, void *payload, uint32_t len){
    ReplyMsg r;

    if(len < sizeof r){
        printf("[Client] Got a malformed reply from the scheduler.\n");
        c->pending = PENDING_NONE;
        return;
    }

    memcpy(&r, payload, sizeof r);
    r.text[MAX_REASON - 1] = '\0';

    Pending was = c->pending;
    c->pending = PENDING_NONE;

    if(was == PENDING_LOGS) logs_finish(c);

    if(was == PENDING_SUBMIT){
        if(r.code == REPLY_OK){
            printf("[Client] Job submitted.\n");
            printf("[Client] Job ID assigned: %u\n", r.id);
        }
        else if(r.code == REPLY_WAITING){
            printf("[Client] Job submitted (%s).\n", r.text[0] ? r.text : "WAITING");
            printf("[Client] Job ID assigned: %u\n", r.id);
        }
        else if(r.code == REPLY_CRON_OK){
            printf("[Client] Cron template registered.\n");
            printf("[Client] Template ID assigned: %u\n", r.id);
        }
        else if(r.code == REPLY_DEP_CANCELLED){
            printf("[Client] Job submitted but CANCELLED (%s).\n", r.text);
            printf("[Client] Job ID assigned: %u\n", r.id);
        }
        else if(r.code == REPLY_QUEUE_FULL){
            printf("[Client] The job queue is full. Try again later.\n");
        }
        else{
            printf("[Client] Submit failed: %s\n", r.text);
        }
        return;
    }

    if(was == PENDING_CANCEL && r.code == REPLY_OK){
        printf("[Client] Cancel requested for Job %u.\n", c->cancel_job);
        return;
    }

    // migrate: the schedulers text says everything
    if(was == PENDING_MIGRATE){
        printf("[Client] %s\n", r.text[0] ? r.text : (r.code == REPLY_OK ? "Migrate requested." : "request failed"));
        return;
    }

    if(was == PENDING_CANCEL_CRON && r.code == REPLY_OK){
        printf("[Client] Cron template %u cancelled.\n", c->cancel_cron);
        return;
    }

    if(r.code != REPLY_OK)
        printf("[Client] Error: %s\n", r.text[0] ? r.text : "request failed");
    else if(r.text[0])
        printf("[Client] %s\n", r.text);
}

// reads one message from the schedule, -1 means the connection is gone
int handle_server_message(Client *c){
    MsgHeader h;
    void *payload = NULL;

    if(recv_msg(c->sock, &h, &payload) < 0)
        return -1;

    switch(h.type){
    case MSG_EVENT:
        // followed output may stop in the middle of a line, finish it before the event
        if(c->pending == PENDING_LOGS && c->log_line_open){
            putchar('\n');
            c->log_line_open = 0;
        }
        print_text(payload, h.length, c->pending == PENDING_NONE);
        break;

    case MSG_REPLY_TEXT:
        print_text(payload, h.length, 0);
        c->pending = PENDING_NONE;
        break;

    case MSG_REPLY:
        handle_reply(c, payload, h.length);
        break;

    case MSG_LOGS_DATA:
        logs_handle_data(c, payload, h.length);
        break;
 
    case MSG_LOGS_END:
        logs_handle_end(c, payload, h.length);
        break;

    default:
        break;
    }

    free(payload);
    return 0;
}
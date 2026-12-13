#ifndef CLIENT_CLIENT_H
#define CLIENT_CLIENT_H

#include "common/types.h"

// what the client is waiting on, PENDING_NONE means idle
typedef enum {
    PENDING_NONE,
    PENDING_SUBMIT,
    PENDING_NODES,
    PENDING_STATUS,
    PENDING_CANCEL,
    PENDING_LOGS,
    PENDING_CRONS,
    PENDING_CANCEL_CRON,
    PENDING_MIGRATE,
} Pending;

typedef struct {
    int sock;
    char user[MAX_USERNAME + 1];
    int discovery_port;
    int has_fallback;
    char fallback_ip[46];
    int fallback_port;
    Pending pending;
    uint32_t cancel_job;
    uint32_t cancel_cron;
    uint32_t log_job;
    int log_follow;
    int log_stopping;
    int log_line_open;
} Client;

// return codes of run_command()
#define CMD_OK    0
#define CMD_QUIT  1
#define CMD_LOST (-1)

// connection.c
int client_connect(Client *c);
int client_reconnect(Client *c);

// login.c
int username_is_valid(char *name);
int login_ask_username(char *out);
int login_send(Client *c);

// events.c
int handle_server_message(Client *c);

// commands.c
int run_command(Client *c, char *line);
int parse_uint(char *s, uint32_t *out);

// submit.c
int cmd_submit(Client *c, char **args, int n);

//logs.c
int cmd_logs(Client *c, char **args, int n);
void logs_handle_data(Client *c, void *payload, uint32_t len);
void logs_handle_end(Client *c, void *payload, uint32_t len);
void logs_finish(Client *c);
int logs_following(Client *c);
int logs_check_interrupt(Client *c);

#endif
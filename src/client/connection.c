#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "client.h"
#include "common/discovery.h"
#include "common/log.h"
#include "common/net.h"

// discovery first, fallback address only if discovery fails, does not log in
int client_connect(Client *c){
    char ip[46];
    int port = 0;

    if(discovery_find_scheduler(c->discovery_port, ip, sizeof ip, &port) == 0){
    }
    else if(c->has_fallback){
        snprintf(ip, sizeof ip, "%s", c->fallback_ip);
        port = c->fallback_port;
        log_line("CLIENT", "No discovery reply, using fallback %s:%d", ip, port);
    }
    else{
        log_line("CLIENT", "No discovery reply and no fallback address given.");
        return -1;
    }

    int fd = tcp_connect(ip, port);
    if(fd < 0){
        log_line("CLIENT", "Could not connect to the scheduler at %s:%d", ip, port);
        return -1;
    }

    c->sock = fd;
    logs_finish(c); //new connection, forget any pending request and logs state
    printf("[Client] Connected to Scheduler.\n");
    return 0;
}

// retries until connected and the username is resent
int client_reconnect(Client *c){
    if(c->pending == PENDING_LOGS)
        printf("[Client] Log output stopped: the connection was lost.\n");

    if(c->sock >= 0){
        close(c->sock);
        c->sock = -1;
    }

    printf("[Client] Lost connection to the scheduler. Trying to reconnect...\n");

    while(1){
        if(client_connect(c) == 0){
            if(login_send(c) == 0){
                printf("[Client] Reconnected. Logged in as %s.\n", c->user);
                return 0;
            }
            close(c->sock);
            c->sock = -1;
        }
        sleep(2);
    }
}
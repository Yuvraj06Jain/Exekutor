#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "common/log.h"
#include "common/net.h"
#include "scheduler/server.h"

#define SEND_TIMEOUT_SEC 2

typedef struct{
    int fd;
    char ip[INET6_ADDRSTRLEN];
}ConnArg;

// First message decides the role: REGISTER = worker, CLIENT_LOGIN = client, anything else is closed
static void *conn_thread(void *arg){
    ConnArg *ca = arg;
    MsgHeader h;
    void *payload = NULL;

    if(recv_msg(ca->fd, &h, &payload) < 0){
        close(ca->fd);
    }else if(h.type == MSG_REGISTER){
        worker_session(ca->fd, ca->ip, &h, payload);
    }else if(h.type == MSG_CLIENT_LOGIN){
        client_session(ca->fd, ca->ip, &h, payload);
    }else{
        log_line("SCHEDULER", "Connection from %s sent unexpected message type %u first; closing.", ca->ip, h.type);
        close(ca->fd);
    }

    free(payload);
    free(ca);
    return NULL;
}

void server_run(int listen_fd){
    for(;;){
        struct sockaddr_storage peer;
        socklen_t plen = sizeof peer;
        int fd = accept(listen_fd, (struct sockaddr *)&peer, &plen);
        if(fd < 0){
            if(errno != EINTR && errno != ECONNABORTED)
                log_line("SCHEDULER", "accept() failed: %s", strerror(errno));
            continue;
        }

        // ASSUMPTION: a send that can't finish in 2 s fails, so a frozen peer can't hold up the scheduler thread
        struct timeval tv = {SEND_TIMEOUT_SEC, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

        ConnArg *ca = malloc(sizeof *ca);
        if(!ca){
            close(fd);
            continue;
        }
        ca->fd = fd;
        strcpy(ca->ip, "?");
        if(peer.ss_family == AF_INET)
            inet_ntop(AF_INET, &((struct sockaddr_in *)&peer)->sin_addr, ca->ip, sizeof ca->ip);
        else if(peer.ss_family == AF_INET6)
            inet_ntop(AF_INET6, &((struct sockaddr_in6 *)&peer)->sin6_addr, ca->ip, sizeof ca->ip);

        pthread_t t;
        if(pthread_create(&t, NULL, conn_thread, ca) != 0){
            log_line("SCHEDULER", "Cannot start a thread for connection from %s; closing it.", ca->ip);
            close(fd);
            free(ca);
            continue;
        }
        pthread_detach(t);
    }
}

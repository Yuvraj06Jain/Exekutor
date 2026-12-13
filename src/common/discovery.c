// this file has
// finder    - what a worker/client runs to locate the scheduler
// responder - what the scheduler runs in a background thread to answer the finders

#define _GNU_SOURCE
#define _DEFAULT_SOURCE

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "common/discovery.h"
#include "common/log.h"
#include "common/types.h"

#define FIND_MAGIC "DCC_FIND"
#define HERE_MAGIC "DCC_HERE"

typedef struct {
    char magic[8];
    uint32_t tcp_port;
} DiscoveryPacket;

// Name shown in the log lines of the finder Changed with discovery_set_log_tag().
static char log_tag[32] = "DISCOVERY";

void discovery_set_log_tag(char *tag){
    if(tag == NULL)
        return;
    snprintf(log_tag, sizeof log_tag, "%s", tag);
}


//  FINDER (worker and client side)

static long long now_ms(void){
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// Sends one where are you packet to one IPv4 address
static void send_request_to(int fd, uint32_t ip, int port){
    DiscoveryPacket req;
    memset(&req, 0, sizeof req);
    memcpy(req.magic, FIND_MAGIC, 8);

    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)port);
    to.sin_addr.s_addr = htonl(ip);

    sendto(fd, &req, sizeof req, 0, (struct sockaddr *)&to, sizeof to);
}

// Sends the request to every place the scheduler could be listening
static void send_to_all(int fd, int port){
    send_request_to(fd, INADDR_BROADCAST, port);
    send_request_to(fd, INADDR_LOOPBACK, port);

    struct ifaddrs *list = NULL;
    if(getifaddrs(&list) < 0)
        return;

    for(struct ifaddrs *a = list; a != NULL; a = a->ifa_next){
        // Only IPv4 interfaces that are up can broadcast and arent loopback
        if(a->ifa_addr == NULL || a->ifa_addr->sa_family != AF_INET)
            continue;
        if(!(a->ifa_flags & IFF_UP) || !(a->ifa_flags & IFF_BROADCAST))
            continue;
        if(a->ifa_flags & IFF_LOOPBACK)
            continue;
        if(a->ifa_broadaddr == NULL)
            continue;

        struct sockaddr_in *b = (struct sockaddr_in *)a->ifa_broadaddr;
        send_request_to(fd, ntohl(b->sin_addr.s_addr), port);
    }

    freeifaddrs(list);
}

// Waits up to timeout_ms for a proper reply
// Returns 0 and fills ip_out / *port_out when one arrives and  -1 on timeout
static int wait_for_reply(int fd, int timeout_ms, char *ip_out, size_t ip_len, int *port_out){
    long long start = now_ms();

    while(1){
        long long left = timeout_ms - (now_ms() - start);
        if(left <= 0)
            return -1;

        struct pollfd p;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;

        int ready = poll(&p, 1, (int)left);
        if(ready < 0){
            if(errno == EINTR)     // interrupted by a signal just wait again
                continue;
            return -1;
        }
        if(ready == 0)              // timed out
            return -1;

        DiscoveryPacket rep;
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;
        ssize_t n = recvfrom(fd, &rep, sizeof rep, 0, (struct sockaddr *)&from, &from_len);

        if(n != (ssize_t)sizeof rep)
            continue;
        if(memcmp(rep.magic, HERE_MAGIC, 8) != 0)
            continue;

        uint32_t port = ntohl(rep.tcp_port);
        if(port == 0 || port > 65535)
            continue;

        // The scheduler IP is whoever sent us this reply
        if(inet_ntop(AF_INET, &from.sin_addr, ip_out, (socklen_t)ip_len) == NULL)
            continue;

        *port_out = (int)port;
        return 0;
    }
}

int discovery_find_scheduler(int udp_port, char *ip_out, size_t ip_len, int *tcp_port_out){
    if(udp_port <= 0)
        udp_port = DEFAULT_DISCOVERY_PORT;

    log_line(log_tag, "Looking for scheduler via UDP discovery (port %d)...", udp_port);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0){
        log_line(log_tag, "Discovery failed: cannot create UDP socket (%s).", strerror(errno));
        return -1;
    }

    int yes = 1;
    if(setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof yes) < 0){
        log_line(log_tag, "Discovery failed: cannot enable broadcast (%s).", strerror(errno));
        close(fd);
        return -1;
    }

    //Resending if no answer
    for(int attempt = 1; attempt <= DISCOVERY_RETRIES; attempt++){
        send_to_all(fd, udp_port);

        if(wait_for_reply(fd, DISCOVERY_TIMEOUT * 1000, ip_out, ip_len, tcp_port_out) == 0){
            log_line(log_tag, "Scheduler found at %s:%d (UDP discovery, attempt %d).",
                     ip_out, *tcp_port_out, attempt);
            close(fd);
            return 0;
        }

        log_line(log_tag, "No discovery reply (attempt %d/%d).", attempt, DISCOVERY_RETRIES);
    }

    // Caller decides what to do now (use the fallback address or exit)
    log_line(log_tag, "Discovery failed after %d attempts.", DISCOVERY_RETRIES);
    close(fd);
    return -1;
}


//  RESPONDER (scheduler side)

// The background thread gets its settings through this struct because a thread function can only take one pointer argument.
typedef struct {
    int fd;             //  UDP socket
    int tcp_port;       // the port we tell people to connect to
} ResponderArgs;

// Body of the responder thread. It never returns while the scheduler runs wait. for a packet check it is a real request send back our TCP port
static void *responder_thread(void *arg){
    // Copy the settings and free the heap struct so we dont leak it.
    ResponderArgs a = *(ResponderArgs *)arg;
    free(arg);

    while(1){
        DiscoveryPacket req;
        struct sockaddr_in from;
        socklen_t from_len = sizeof from;

        // Blocks here until somebody sends something to our port.
        ssize_t n = recvfrom(a.fd, &req, sizeof req, 0, (struct sockaddr *)&from, &from_len);
        if(n < 0){
            if(errno == EINTR)
                continue;
            log_line("SCHEDULER", "Discovery responder stopped: %s", strerror(errno));
            close(a.fd);
            return NULL;
        }

        // Ignore anything that isnt exactly one of our requests
        if(n != (ssize_t)sizeof req || memcmp(req.magic, FIND_MAGIC, 8) != 0)
            continue;

        // Build the reply and send it straight back to whoever asked
        DiscoveryPacket rep;
        memset(&rep, 0, sizeof rep);
        memcpy(rep.magic, HERE_MAGIC, 8);
        rep.tcp_port = htonl((uint32_t)a.tcp_port);

        if(sendto(a.fd, &rep, sizeof rep, 0, (struct sockaddr *)&from, from_len) < 0){
            log_line("SCHEDULER", "Discovery reply failed: %s", strerror(errno));
            continue;
        }

        char ip[INET_ADDRSTRLEN] = "?";
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
        log_line("SCHEDULER", "Discovery request from %s answered (TCP port %d).", ip, a.tcp_port);
    }
}

int discovery_responder_start(int udp_port, int tcp_port){
    if(udp_port <= 0)
        udp_port = DEFAULT_DISCOVERY_PORT;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if(fd < 0){
        log_line("SCHEDULER", "Discovery responder: cannot create socket (%s).", strerror(errno));
        return -1;
    }

    // Restart the scheduler right away not to fail with address already in use
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof yes);
#endif

    // Listen on all interfaces on the discovery port
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)udp_port);

    if(bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0){
        log_line("SCHEDULER", "Discovery responder: cannot bind UDP port %d (%s).",
                 udp_port, strerror(errno));
        close(fd);
        return -1;
    }

    ResponderArgs *args = malloc(sizeof *args);
    if(args == NULL){
        close(fd);
        return -1;
    }
    args->fd = fd;
    args->tcp_port = tcp_port;

    // Run the answering loop in the background. Detached = nobody needs to pthread_join it it just lives until the program exits
    pthread_t tid;
    if(pthread_create(&tid, NULL, responder_thread, args) != 0){
        log_line("SCHEDULER", "Discovery responder: cannot start thread.");
        free(args);
        close(fd);
        return -1;
    }
    pthread_detach(tid);

    log_line("SCHEDULER", "Discovery responder listening on UDP port %d.", udp_port);
    return 0;
}
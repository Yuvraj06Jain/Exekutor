#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "common/discovery.h"
#include "common/log.h"
#include "common/net.h"
#include "scheduler/config.h"
#include "scheduler/queue.h"
#include "scheduler/sched.h"
#include "scheduler/server.h"

int main(int argc, char **argv){
    SchedulerConfig cfg;
    if(sched_config_parse(argc, argv, &cfg) < 0){
        sched_usage(argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN); // SIGPIPE ignoring so that writing to a closed socket returns an error instead of killing us.

    int listen_fd = tcp_listen(cfg.port);
    if(listen_fd < 0){
        log_line("SCHEDULER", "Cannot listen on TCP port %d (in use or not allowed).", cfg.port);
        return 1;
    }

    log_line("SCHEDULER", "Started on port %d. Algorithm: %s", cfg.port, sched_algo_name(cfg.algo));

    // ASSUMPTION: if discovery can't start we keep running; the CLI fallback address still works
    if(discovery_responder_start(cfg.discovery_port, cfg.port) < 0)
        log_line("SCHEDULER", "Continuing without discovery; workers/clients must use the fallback address.");

    // Ready message
    log_line("SCHEDULER", "Listening for incoming connections...");

    jq_init();
    if(sched_start(cfg.algo) < 0){
        log_line("SCHEDULER", "Cannot start the scheduler thread.");
        return 1;
    }

    server_run(listen_fd);
    return 0;
}

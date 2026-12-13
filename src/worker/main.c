#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#include "common/log.h"
#include "worker/binary_cache.h"
#include "worker/capacity.h"
#include "worker/config.h"
#include "worker/connect.h"
#include "worker/job.h"
#include "worker/loop.h"
#include "worker/sandbox.h"

#define RECONNECT_DELAY_SEC 3

int main(int argc, char **argv){
    WorkerConfig cfg;
    if(worker_config_parse(argc, argv, &cfg) < 0){
        worker_usage(argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);           //handle closed socket writes as errors
    loop_install_signal_handlers();

    clamp_capacity(&cfg); 
    sandbox_check_privileges();         //warn if jobs cant be isolated

    if(bcache_init() < 0) return 1;

    int first_attempt = 1;              //fail if first connection fails nd retry after a later disconnect

    while(!loop_stop_requested()){
        uint32_t worker_id = 0;
        int sock = connect_to_scheduler(&cfg);
        if(sock >= 0 && register_with_scheduler(sock, &cfg, &worker_id) < 0){
            close(sock);
            sock = -1;
        }

        if(sock < 0){
            if(first_attempt){
                log_line("WORKER", "Could not reach a scheduler. Exiting.");
                return 1;
            }
            log_line("WORKER", "No scheduler reachable. Trying again in %d seconds...", RECONNECT_DELAY_SEC);
            sleep(RECONNECT_DELAY_SEC);
            continue;
        }
        first_attempt = 0;

        char tag[32];
        snprintf(tag, sizeof tag, "WORKER %u", worker_id);
        log_line(tag, "Registered successfully. ID: %u. Capacity: %d Cores, %dMB RAM, %d GPUs.", worker_id, cfg.cores, cfg.ram_mb, cfg.gpus);

        if(bcache_send_inventory(sock, tag) < 0) log_line(tag, "Could not send the cache inventory.");

        int why = run_loop(sock, worker_id, tag);

        //stop jobs bcz this scheduler conn is gone
        int killed = jobs_kill_all();
        close(sock);

        if(why == LOOP_DRAINED){
            log_line(tag, "Drain complete, all jobs finished. Exiting.");
            return 0;
        }
        if(why == LOOP_STOP){
            log_line(tag, "Force quit. Killed %d running job(s).", killed);
            return 0;
        }
        if(loop_draining() || loop_stop_requested()){
            log_line(tag, "Lost the scheduler while shutting down. Killed %d running job(s). Exiting.", killed);
            return 0;
        }
        log_line(tag, "Killed %d running job(s). Registering again as a new worker...", killed);
    }
    return 0;
}
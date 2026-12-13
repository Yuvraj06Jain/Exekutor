#ifndef SCHEDULER_CONFIG_H
#define SCHEDULER_CONFIG_H

typedef enum{
    ALGO_FIFO,
    ALGO_PRIORITY
}SchedulerAlgo;


typedef struct{
    int port;               // TCP port
    SchedulerAlgo algo;     // algorithm
    int discovery_port;     //UDP discovery port
}SchedulerConfig;


int sched_config_parse(int argc, char **argv, SchedulerConfig *cfg);
void sched_usage(char *prog);
char *sched_algo_name(SchedulerAlgo a);

#endif

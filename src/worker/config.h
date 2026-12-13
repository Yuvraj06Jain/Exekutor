#ifndef WORKER_CONFIG_H
#define WORKER_CONFIG_H

typedef struct{
    int  has_fallback;
    char fallback_ip[46];
    int  fallback_port;
    int  cores;
    int  ram_mb;
    int  gpus;
    int  discovery_port;
}WorkerConfig;

int  worker_config_parse(int argc, char **argv, WorkerConfig *cfg);
void worker_usage(char *prog);

#endif
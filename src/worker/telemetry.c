#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "worker/capacity.h"
#include "worker/telemetry.h"

uint32_t cpu_load_pct(void){
    double load;
    int cores = machine_cores();
    if(cores <= 0 || getloadavg(&load, 1) < 1) return 0;

    double pct = load / cores * 100.0;
    if(pct < 0) pct = 0;
    if(pct > 100) pct = 100;
    return (uint32_t)pct;
}

//VmRSS and VmHWM from /proc/<pid>/status, in kb
static int read_status(pid_t pid, JobTelemetry *t){
    char path[64], line[256];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    FILE *f = fopen(path, "r");
    if(f == NULL) return -1;

    unsigned long v;
    while(fgets(line, sizeof line, f)){
        if(sscanf(line, "VmRSS: %lu", &v) == 1) t->rss_kb = (uint32_t)v;
        else if(sscanf(line, "VmHWM: %lu", &v) == 1 && v > t->peak_rss_kb) t->peak_rss_kb = (uint32_t)v;
    }
    fclose(f);
    return 0;
}

//page faults and cpu time from /proc/<pid>/stat
static int read_stat(pid_t pid, JobTelemetry *t){
    char path[64], line[1024];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if(f == NULL) return -1;
    char *got = fgets(line, sizeof line, f);
    fclose(f);
    if(got == NULL) return -1;

    char *p = strrchr(line, ')');       //process name can hold spaces so start after its ')'
    if(p == NULL) return -1;

    unsigned long minflt, majflt, utime, stime;
    if(sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %lu %*u %lu %*u %lu %lu", &minflt, &majflt, &utime, &stime) != 4) return -1;

    long ticks = sysconf(_SC_CLK_TCK);
    if(ticks <= 0) ticks = 100;
    t->page_faults = (uint32_t)(minflt + majflt);
    t->cpu_ms = (uint32_t)((utime + stime) * 1000 / (unsigned long)ticks);
    return 0;
}

int telemetry_read(pid_t pid, JobTelemetry *t){
    if(read_status(pid, t) < 0) return -1;
    return read_stat(pid, t);
}


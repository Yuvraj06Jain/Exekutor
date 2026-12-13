#include <stdarg.h>
#include <stdio.h>
#include <time.h>

#include "common/checkpoint.h"
#include "common/deps.h"
#include "scheduler/jobinfo.h"

// appends to buf at *off, silently stops when the buffer is full
static void put(char *buf, size_t n, size_t *off, char *fmt, ...){
    if(*off >= n){
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(buf + *off, n - *off, fmt, ap);
    va_end(ap);
    if(w > 0){
        *off += (size_t)w;
    }
}

// whole MB from 10 MB up, one decimal below that so small jobs don't show 0MB
static void fmt_ram(char *out, size_t n, uint32_t kb){
    if(kb >= 10 * 1024){
        snprintf(out, n, "%uMB", kb / 1024);
    }
    else{
        snprintf(out, n, "%.1fMB", kb / 1024.0);
    }
}

static int is_final(JobState s){
    return s == COMPLETED || s == FAILED || s == CANCELLED || s == FAILED_PERMANENT;
}

void jobinfo_format(Job *j, char *buf, size_t n){
    char where[32] = "None";
    if(j->worker_id != 0){
        snprintf(where, sizeof where, "Worker %u", j->worker_id);
    }

    size_t off = 0;
    put(buf, n, &off, "[Job %u] Status: %s\n", j->id, job_state_name(j->state));
    put(buf, n, &off, "[Job %u] User: %s\n", j->id, j->user);

    // Section 8 and 12 information
    if(j->state == WAITING){
        char waiting[256];
        deps_describe(j, waiting, sizeof waiting);
        if(waiting[0] != '\0'){
            put(buf, n, &off, "[Job %u] %s\n", j->id, waiting);
        }
    }
    if(j->spec.group_id != 0){
        put(buf, n, &off, "[Job %u] Group: %u\n", j->id, j->spec.group_id);
    }
    if(j->cron_id != 0){
        put(buf, n, &off, "[Job %u] Created by cron %u (run #%u)\n", j->id, j->cron_id, j->cron_run);
    }

    char ram[32];
    // 5D: live numbers while running, final numbers once it has ended (it must have run at least once)
    if(j->state == RUNNING){
        fmt_ram(ram, sizeof ram, j->rss_kb);
        put(buf, n, &off, "  - Current RAM: %s / %uMB Limit\n", ram, j->spec.ram_mb);
        put(buf, n, &off, "  - Page Faults: %u\n", j->page_faults);
        put(buf, n, &off, "  - CPU Time: %.1fs\n", j->cpu_ms / 1000.0);
    }
    else if(is_final(j->state) && j->attempts > 0){
        fmt_ram(ram, sizeof ram, j->peak_rss_kb);
        put(buf, n, &off, "  - Peak RAM: %s / %uMB Limit\n", ram, j->spec.ram_mb);
        put(buf, n, &off, "  - Page Faults: %u\n", j->page_faults);
        put(buf, n, &off, "  - CPU Time: %.1fs\n", j->cpu_ms / 1000.0);
    }

    // why it failed or was cancelled
    if(is_final(j->state) && j->state != COMPLETED && j->reason[0] != '\0'){
        put(buf, n, &off, "[Job %u] Reason: %s\n", j->id, j->reason);
    }
    put(buf, n, &off, "[Job %u] Assigned to: %s\n", j->id, where);

    // Section 14
    char ckpt[96];
    checkpoint_describe(j, time(NULL), ckpt, sizeof ckpt);
    put(buf, n, &off, "[Job %u] Checkpoint: %s\n", j->id, ckpt);
}
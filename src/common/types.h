#ifndef COMMON_TYPES_H
#define COMMON_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

// Constants
#define DEFAULT_DISCOVERY_PORT 9999     // Default UDP discovery port
#define DISCOVERY_TIMEOUT 2
#define DISCOVERY_RETRIES 3      // UDP attempts before using the fallback address
#define HEARTBEAT_INTERVAL 2
#define JOB_QUEUE_CAPACITY 1024     // Job Queue Capacity
#define AGING_INTERVAL 10       // PRIORITY mode improves priority by 1 per 10 s queued
#define JOB_OUTPUT_POLL 500      // worker tails output.log this often

#define HEARTBEAT_SUSPECT_MISSES 1      // ALIVE -> SUSPECTED after this many missed heartbeats
#define HEARTBEAT_DEAD_MISSES 3         // SUSPECTED -> DEAD after this many in a row
#define MAX_JOB_ATTEMPTS 3              // a job runs at most this many times before FAILED_PERMANENT
#define LOG_BUFFER_BYTES 65536          // scheduler keeps the last 64 KB of each job's output

#define MAX_USERNAME 31
#define MAX_PATH_LEN 512
#define MAX_REASON 256

#define MAX_DEPENDS 32          // entries in one -depends-on list ("1,2,g3" is 3)
#define CRON_CHECK_INTERVAL 1   // seconds between two looks at the cron templates
#define QUOTA_PERCENT 50        // over quota: user_cores * 100 > total_cores * QUOTA_PERCENT

// programs are identified by SHA-1, kept as 40 hex chars + '\0'
#define HASH_HEX_LEN 40
#define HASH_STR_LEN (HASH_HEX_LEN + 1)
#define MAX_WORKER_CACHE 128                // hashes the scheduler remembers per worker, extra ones are just resent
#define CACHE_DIR_ENV "OSN_CACHE_DIR"
#define CACHE_SIZE_ENV "OSN_CACHE_SIZE_MB"
#define DEFAULT_CACHE_DIR "cache"
#define DEFAULT_CACHE_SIZE_MB 512

#define CHECKPOINT_ENV "OSN_CHECKPOINT_DIR"
#define CHECKPOINT_SUBDIR "checkpoint"      // inside /tmp/osn_job_<id>
#define CHECKPOINT_FILE "state"
#define CHECKPOINT_POLL 500                 // ms between two looks at the state file
#define MAX_CHECKPOINT_BYTES 65536
#define MIGRATE_KILL_DELAY 2                // s from SIGTERM to SIGKILL

// Job States 
typedef enum{
    QUEUED, 
    RUNNING, 
    COMPLETED, 
    FAILED,
    CANCELLED,
    WAITING,
    LOST,
    FAILED_PERMANENT,
    JOB_STATE_COUNT
}JobState;

// Worker States
typedef enum{
    ALIVE,
    SUSPECTED,
    DEAD,
    DRAINING,
    WORKER_STATE_COUNT
}WorkerState;

char *job_state_name(JobState s);
char *worker_state_name(WorkerState s);

// one -depends-on entry as typed: "7" -> {0, 7}, "g3" -> {1, 3}
typedef struct{
    uint32_t is_group;
    uint32_t id;
}DepRef;

// JOB SUBMIT PACKET
typedef struct{
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t time_sec;
    uint32_t gpus;
    uint32_t prio;
    char binary[MAX_PATH_LEN];

    // optional flags, 0 when not given
    uint32_t preemptible;
    uint32_t group_id;          // 0 = no group
    uint32_t every_sec;         // > 0 registers a cron template instead of a job, rejected together with -depends-on
    uint32_t dep_count;
    DepRef deps[MAX_DEPENDS];
} JobSpec;

// SERVER SIDE JOB REGISTRY
typedef struct Job{
    uint32_t id;
    char user[MAX_USERNAME + 1];        // Who submitted it
    JobSpec spec;
    JobState state;
    uint32_t worker_id;         // 0 = No Assigned Worker
    int binary_is_path_command;         // For simple path commands
    time_t submit_time;     // FOR FIFO ORDERING
    time_t queued_since;        // FOR PRIORTY CALCUALATION
    time_t start_time;
    time_t end_time;

    uint32_t attempts;          // times the job has been started
    char cancelled_by[MAX_USERNAME + 1];        // empty if nobody cancelled it
    char reason[MAX_REASON];    // why it failed or was cancelled

    // latest telemetry from the worker's heartbeats
    uint32_t rss_kb;
    uint32_t peak_rss_kb;
    uint32_t page_faults;
    uint32_t cpu_ms;

    // dependencies resolved at submit time (groups expanded, no duplicates), malloc'd by deps_resolve()
    uint32_t *dep_ids;
    uint32_t dep_ids_count;

    uint32_t preempted_for;     // victim: the priority 1 job it made room for
    uint32_t preempt_worker;    // priority 1 job: worker killing victims for it

    uint32_t cron_id;           // template that created it, 0 = normal submit
    uint32_t cron_run;

    char hash[HASH_STR_LEN];    // SHA-1 of the program, "" = run by path

    // latest checkpoint, managed by common/checkpoint.c
    char *ckpt_data;
    uint32_t ckpt_size;
    uint32_t ckpt_seq;          // 0 = none yet
    time_t ckpt_time;

    uint32_t migrating;         // 1 from the migrate request until the worker reports the job stopped
    uint32_t migrated_from;     // worker it left, avoided by the next start if another worker qualifies

    struct Job *next;
}Job;


// Worker Description
typedef struct Worker{
    uint32_t id;
    int fd;
    WorkerState state;
    uint32_t cores_total;
    uint32_t cores_free;
    uint32_t ram_total_mb;
    uint32_t ram_free_mb;
    uint32_t gpus_total;
    uint32_t gpus_free;
    uint32_t running_jobs;
    time_t last_heartbeat;
    uint32_t missed_heartbeats;     // reset to 0 by every heartbeat
    uint32_t cpu_load_pct;          // from the last heartbeat, 0-100

    // programs the scheduler thinks this worker has cached
    char cached[MAX_WORKER_CACHE][HASH_STR_LEN];
    uint32_t cached_count;

    char ip[46];
    struct Worker *next;
}Worker;


// Cron template (scheduler side), its ids are separate from job ids
typedef struct CronTemplate{
    uint32_t id;
    char user[MAX_USERNAME + 1];
    JobSpec spec;                       // copied into every job it creates
    int binary_is_path_command;
    uint32_t runs;                      // copies created so far
    time_t next_run;
    int cancelled;                      // 1 after cancel-cron
    struct CronTemplate *next;
}CronTemplate;

#endif

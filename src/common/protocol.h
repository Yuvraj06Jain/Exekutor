//This file stores the exact bytes that travel between the three parts/ More like the structs and enum definations for the messages between the three.


#ifndef COMMON_PROTOCOL_H
#define COMMON_PROTOCOL_H

#include "common/types.h"

typedef struct{
    uint32_t type;
    uint32_t length;
}MsgHeader;

#define MAX_PAYLOAD (256u * 1024u * 1024u)    // recv_msg rejects anything bigger

// Types of Messages
typedef enum{
    // Worker and Scheduler
    MSG_REGISTER = 1,       // Worker Registration Message
    MSG_REGISTER_ACK = 2,   // Ack Message
    MSG_HEARTBEAT = 3,      // Heartbeat Message
    MSG_JOB_ASSIGN = 4,     // Job Assignment Message
    MSG_JOB_UPDATE = 5,     // JOb Update Message
    MSG_JOB_OUTPUT = 6,     // Job Output Message
    MSG_JOB_CANCEL = 7,     // Scheduler to Worker: kill this job (JobCancelMsg)
    MSG_WORKER_DRAIN = 8,   // Worker to Scheduler: worker started draining (no payload)

    MSG_JOB_PREEMPT = 9,        // Scheduler to Worker: kill this job to make room (JobCancelMsg), reported as CANCELLED
    MSG_BINARY_DATA = 10,       // Scheduler to Worker: a program file (BinaryDataMsg + bytes)
    MSG_CACHE_MISS = 11,        // Worker to Scheduler: cached program is missing (CacheMissMsg)
    MSG_CACHE_INVENTORY = 12,   // Worker to Scheduler: full cache list (CacheEntry list)
    MSG_CHECKPOINT = 13,        // Worker to Scheduler: new checkpoint of a running job (CheckpointMsg + bytes, seq 0)
    MSG_CHECKPOINT_RESTORE = 28,    // Scheduler to Worker: checkpoint for job_id's next MSG_JOB_ASSIGN, sent before its MSG_BINARY_DATA
    MSG_JOB_MIGRATE = 29,       // Scheduler to Worker: SIGTERM, SIGKILL after MIGRATE_KILL_DELAY s (JobCancelMsg); any exit after it is reported CANCELLED

    // Client to Scheduler
    MSG_CLIENT_LOGIN = 14,       // Client Login Message
    MSG_SUBMIT = 15,             // Job Submit Message
    MSG_NODES_REQ = 16,          // NO Payload Message
    MSG_STATUS_REQ = 17,         // Status Request Message
    MSG_CANCEL_REQ = 18,         // cancel <id> (IdReq)
    MSG_LOGS_REQ = 19,           // logs <id> [-f] (LogsReq)
    MSG_LOGS_STOP = 20,          // Ctrl+C during logs -f (IdReq)

    MSG_CRONS_REQ = 21,          // crons (no payload), answered with MSG_REPLY_TEXT
    MSG_CANCEL_CRON_REQ = 22,    // cancel-cron <id> (IdReq)
    MSG_MIGRATE_REQ = 30,        // migrate <id> (IdReq), answered with MSG_REPLY

    // Scheduler to Client
    MSG_REPLY = 23,             // Message Reply
    MSG_REPLY_TEXT = 24,        // Raw bytes Message (CLIENT PRINTS AS IT IS) (REPLY TO STATUS OR NODES REQ)
    MSG_EVENT = 25,             // Raw text Message  (CLIETN PRINTS AS IT IS) (STATUS CHANGE OF A JOB)
    MSG_LOGS_DATA = 26,         // Job output for logs: JobOutputMsg followed by len bytes
    MSG_LOGS_END = 27,          // End of a logs reply (LogsEnd)

    MSG_TYPE_COUNT = 31
} MsgType;


// Worker to Scheduler for Registering
typedef struct{
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t  gpus;
}RegisterMsg;


// Scheduler to Worker for Acking
typedef struct{
    uint32_t worker_id;
}RegisterAck;


// Worker to Scheduler for Heartbeat
// The message is a HeartbeatMsg followed by one JobTelemetry per running job;
// entries = (length - sizeof(HeartbeatMsg)) / sizeof(JobTelemetry)
typedef struct{
    uint32_t worker_id;
    uint32_t cpu_load_pct;
    uint32_t running_jobs;
}HeartbeatMsg;


// usage of one running job, sent inside the heartbeat
typedef struct{
    uint32_t job_id;
    uint32_t rss_kb;
    uint32_t peak_rss_kb;
    uint32_t page_faults;
    uint32_t cpu_ms;
}JobTelemetry;


// Scheduler to Worker for Job Assignment
// neither flag set: the scheduler couldn't read the file, run name as a path
#define ASSIGN_PATH_COMMAND 1u      // DECIDE IF A PATH COMMAND
#define ASSIGN_CACHED_BINARY 2u     // run the cached copy with this hash, also set right after its MSG_BINARY_DATA (MSG_CACHE_MISS if missing)
typedef struct{
    uint32_t job_id;
    uint32_t cores;
    uint32_t ram_mb;
    uint32_t time_sec;
    uint32_t gpus;
    uint32_t flags;
    char name[MAX_PATH_LEN];
    char hash[HASH_STR_LEN];        // "" unless ASSIGN_CACHED_BINARY
}JobAssignMsg;


// Scheduler to Worker for Job Cancel Message (also used by MSG_JOB_PREEMPT)
typedef struct{
    uint32_t job_id;
}JobCancelMsg;


// Scheduler to Worker: this header, then exactly size raw bytes of the program
typedef struct{
    uint32_t job_id;
    uint32_t size;
    char hash[HASH_STR_LEN];
    char name[MAX_PATH_LEN];    // file name only, no folders
}BinaryDataMsg;


// Worker to Scheduler: the cached program for this job is missing
// the worker keeps the assignment and starts the job when the MSG_BINARY_DATA arrives
typedef struct{
    uint32_t job_id;
    char hash[HASH_STR_LEN];
}CacheMissMsg;


// MSG_CHECKPOINT / MSG_CHECKPOINT_RESTORE: this header, then exactly size bytes of the state file
typedef struct{
    uint32_t job_id;
    uint32_t seq;
    uint32_t size;
}CheckpointMsg;


// One program in MSG_CACHE_INVENTORY; entries = length / sizeof(CacheEntry)
typedef struct{
    char hash[HASH_STR_LEN];
}CacheEntry;


// Worker to Scheduler for Job Update Message
typedef struct{
    uint32_t job_id;
    uint32_t worker_id;
    uint32_t new_state;
    char reason[MAX_REASON];
    uint32_t peak_rss_kb;       // final numbers, filled when the job ends
    uint32_t cpu_ms;
}JobUpdateMsg;


// Worker to Scheduler for Job Output Message
typedef struct{
    uint32_t job_id;
    uint32_t len;
}JobOutputMsg;


// Client to Scheduler for Client Login
typedef struct{
    char username[MAX_USERNAME + 1];
}ClientLoginMsg;


// Client to Scheduler for requesting an ID
typedef struct{
    uint32_t id;
}IdReq;


// Client to Scheduler for logs <id> [-f]
typedef struct{
    uint32_t job_id;
    uint32_t follow;        // 1 = keep sending new output until the job ends
}LogsReq;


// Scheduler to Client: no more MSG_LOGS_DATA for this request
// state is the job's state at that moment (a final state means the job has ended)
typedef struct{
    uint32_t job_id;
    uint32_t state;
}LogsEnd;


// FLAGS
#define REPLY_OK         0
#define REPLY_QUEUE_FULL 1
#define REPLY_ERROR      2
#define REPLY_WAITING    3      // submit ok but WAITING, text = "WAITING on Job 1"
#define REPLY_CRON_OK    4      // -every submit ok, id = template id
#define REPLY_DEP_CANCELLED 5   // submit ok but a dependency already failed, job is CANCELLED, text says which


// Scheduler to Client for Reply to Job Assignment
typedef struct{
    int32_t code;
    uint32_t id;
    char text[MAX_REASON];
}ReplyMsg;


#endif

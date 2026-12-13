#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "common/checkpoint.h"
#include "common/fileutil.h"
#include "common/log.h"
#include "common/net.h"
#include "common/types.h"
#include "worker/binary_cache.h"
#include "worker/diagnose.h"
#include "worker/job.h"
#include "worker/loop.h"
#include "worker/output.h"
#include "worker/sandbox.h"
#include "worker/telemetry.h"

#define MAX_OUTPUT_PER_TICK 65536  //keep a job from blocking loop

typedef struct{
    int       in_use;
    uint32_t  job_id;
    pid_t     pid;               
    long long start_ms;
    uint32_t  time_sec;             //wallclock limit
    int       killed_by_timer;
    int       killed_by_cancel;
    int       killed_by_preempt;
    int       killed_by_migrate;
    int       killed_by_memory;
    long long migrate_kill_ms;      //when to SIGKILL after the migrate SIGTERM
    int       waiting_binary;       //assigned but the prog file hasnt arrived yet
    JobAssignMsg assign;
    char      src[BCACHE_PATH_MAX]; //file to copy into the job dir
    char      cache_hash[HASH_STR_LEN];
    JobTelemetry tel;               //latest sample
    off_t     out_offset;           //bytes alr sent from output.log
    char      ckpt_dir[96];         //OSN_CHECKPOINT_DIR of the job
    CheckpointWatch watch;
    int       ckpt_warned;          //unreadable checkpoint logged once
    char     *ckpt_data;            //restored checkpoint, used at launch
    uint32_t  ckpt_size;
}RunningJob;

static RunningJob jobs[MAX_JOBS];

//checkpts sent by scheduler that wait for their job's MSG_JOB_ASSIGN
static struct{
    int      used;
    uint32_t job_id;
    char    *data;
    uint32_t size;
}pending[MAX_JOBS];

static void release_job(RunningJob *j){
    free(j->ckpt_data);
    j->ckpt_data = NULL;
    j->in_use = 0;
}

static int send_update(int sock, uint32_t worker_id, uint32_t job_id, uint32_t state, char *reason, uint32_t peak_rss_kb, uint32_t cpu_ms){
    JobUpdateMsg u;
    memset(&u, 0, sizeof u);
    u.job_id = job_id;
    u.worker_id = worker_id;
    u.new_state = state;
    u.peak_rss_kb = peak_rss_kb;
    u.cpu_ms = cpu_ms;
    if(reason) snprintf(u.reason, sizeof u.reason, "%s", reason);
    return send_msg(sock, MSG_JOB_UPDATE, &u, sizeof u);
}

static int copy_binary(JobAssignMsg *a, char *src, char *local, size_t n){
    char *base = path_base_name(a->name);
    snprintf(local, n, "./%s", base);

    int in = open(src, O_RDONLY);
    if(in < 0){
        log_line("WORKER", "Job %u: cannot read %s: %s", a->job_id, src, strerror(errno));
        return -2;
    }
    int out = open(base, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if(out < 0){
        log_line("WORKER", "Job %u: cannot create copy of %s: %s", a->job_id, base, strerror(errno));
        close(in);
        return -1;
    }

    char buf[8192];
    ssize_t r;
    int rc = 0;
    while((r = read(in, buf, sizeof buf)) > 0){
        if(write_all(out, buf, (size_t)r) < 0){
            rc = -1;
            break;
        }
    }
    if(r < 0) rc = -1;

    fchmod(out, 0755);
    if(geteuid() == 0){
        struct passwd *pw = getpwnam("nobody");
        if(pw == NULL || fchown(out, pw->pw_uid, pw->pw_gid) < 0) rc = -1;
    }
    close(in);
    close(out);
    return rc;
}

//runs in child after fork() before execvp()
static void child_run(int sock, RunningJob *j){
    JobAssignMsg *a = &j->assign;
    setpgid(0, 0);                  //put job in its own process grp
    close(sock);                    //keep scheduler conn in the worker only
    signal(SIGPIPE, SIG_DFL);       //restore default signal handling before exec
    signal(SIGINT, SIG_DFL);        //let job handle these signals itself
    signal(SIGTERM, SIG_DFL);

    if(sandbox_make_dir(a->job_id) < 0) _exit(SANDBOX_FAIL_EXIT);

    char local[MAX_PATH_LEN + 2];
    char *to_run = a->name;
    if(!(a->flags & ASSIGN_PATH_COMMAND)){
        int cr = copy_binary(a, j->src, local, sizeof local);
        if(cr == -2) _exit(127);
        if(cr < 0) _exit(SANDBOX_FAIL_EXIT);
        to_run = local;
    }

    if(sandbox_drop_privileges(a->job_id) < 0) _exit(SANDBOX_FAIL_EXIT);
#ifdef __linux__
    prctl(PR_SET_PDEATHSIG, SIGKILL);   //die with the worker (after setuid which clears it)
#endif
    if(sandbox_set_limits(a->job_id, a->time_sec, a->ram_mb) < 0) _exit(SANDBOX_FAIL_EXIT);

    //give the job empty input and send stdout and stderr to output.log
    int in = open("/dev/null", O_RDONLY);
    int out = open("output.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if(in < 0 || out < 0){
        log_line("WORKER", "Job %u: cannot set up the job's input and output.", a->job_id);
        _exit(SANDBOX_FAIL_EXIT);
    }
    dup2(in, 0);
    dup2(out, 1);
    dup2(out, 2);
    if(in > 2) close(in);
    if(out > 2) close(out);

    setenv(CHECKPOINT_ENV, j->ckpt_dir, 1);

    char *argv[] = { to_run, NULL };
    execvp(to_run, argv);
    _exit(errno == EACCES ? 126 : 127);
}

//converts process exit status into a job state and reason
static void describe_exit(RunningJob *j, int status, uint32_t *state, char *reason, size_t n){
    int sigkilled = WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;

    if(sigkilled && j->killed_by_cancel){
        *state = CANCELLED;
        snprintf(reason, n, j->killed_by_preempt ? "Preempted by a priority 1 job" : "Cancelled by scheduler");
    }
    //any exit after a migrate request counts, timeout must not replace it
    else if(j->killed_by_migrate){
        *state = CANCELLED;
        snprintf(reason, n, "Stopped for migration");
    }
    else if(sigkilled && j->killed_by_memory){
        *state = FAILED;
        snprintf(reason, n, "Memory limit exceeded (%uMB limit)", j->assign.ram_mb);
    }
    //treat a sigkill after deadline as a timeout inc cpu limit kills
    else if(sigkilled && (j->killed_by_timer || now_ms() - j->start_ms >= (long long)j->time_sec * 1000)){
        *state = FAILED;
        snprintf(reason, n, "Wall-clock timeout exceeded (%us limit)", j->time_sec);
    }
    else *state = diagnose_status(status, reason, n);
}

static int launch(int sock, uint32_t worker_id, char *tag, RunningJob *j){
    sandbox_remove_dir(j->job_id);      //leftover dir from a dead worker

    //job dir and checkpt folder are ready b4 job starts so a restored checkpt is not sent back
    char dir[64];
    sandbox_dir_path(j->job_id, dir, sizeof dir);
    checkpoint_dir_path(dir, j->ckpt_dir, sizeof j->ckpt_dir);
    if(sandbox_create_dir(j->job_id) < 0 || checkpoint_setup_dir(j->ckpt_dir, j->ckpt_data, j->ckpt_size) < 0){
        log_line(tag, "Job %u FAILED: cannot prepare its folders.", j->job_id);
        sandbox_remove_dir(j->job_id);
        release_job(j);
        return send_update(sock, worker_id, j->job_id, FAILED, "Could not prepare the job folder", 0, 0);
    }
    checkpoint_watch_init(j->ckpt_dir, &j->watch);
    free(j->ckpt_data);
    j->ckpt_data = NULL;

    pid_t pid = fork();
    if(pid < 0){
        log_line(tag, "Job %u FAILED: fork failed.", j->job_id);
        sandbox_remove_dir(j->job_id);
        release_job(j);
        return send_update(sock, worker_id, j->job_id, FAILED, "fork failed", 0, 0);
    }
    if(pid == 0) child_run(sock, j);

    setpgid(pid, pid);                  //set group from parent too to avoid a race
    j->pid = pid;
    j->waiting_binary = 0;
    j->start_ms = now_ms();
    log_line(tag, "Job %u RUNNING (pid %d)", j->job_id, (int)pid);
    return send_update(sock, worker_id, j->job_id, RUNNING, NULL, 0, 0);
}

int job_start(int sock, uint32_t worker_id, char *tag, JobAssignMsg *a){
    a->name[sizeof a->name - 1] = '\0';
    a->hash[sizeof a->hash - 1] = '\0';
    log_line(tag, "Job %u ASSIGNED, forking...", a->job_id);

    int slot = -1;
    for(int i = 0; i < MAX_JOBS; i++){
        if(!jobs[i].in_use){
            slot = i;
            break;
        }
    }
    if(slot < 0){
        log_line(tag, "Job %u FAILED: too many jobs running at once.", a->job_id);
        return send_update(sock, worker_id, a->job_id, FAILED, "Worker has too many running jobs", 0, 0);
    }

    RunningJob *j = &jobs[slot];
    memset(j, 0, sizeof *j);
    j->in_use = 1;
    j->job_id = a->job_id;
    j->time_sec = a->time_sec;
    j->assign = *a;

    for(int i = 0; i < MAX_JOBS; i++){
        if(!pending[i].used || pending[i].job_id != a->job_id) continue;
        j->ckpt_data = pending[i].data;
        j->ckpt_size = pending[i].size;
        pending[i].used = 0;
        pending[i].data = NULL;
        break;
    }

    if(a->flags & ASSIGN_CACHED_BINARY){
        snprintf(j->cache_hash, sizeof j->cache_hash, "%s", a->hash);
        bcache_path(a->name, a->hash, j->src, sizeof j->src);
        if(!bcache_exists(j->src)){
            log_line(tag, "Job %u: %s is not in the cache, asking the scheduler for it.", a->job_id, path_base_name(a->name));
            j->waiting_binary = 1;
            CacheMissMsg m;
            memset(&m, 0, sizeof m);
            m.job_id = a->job_id;
            snprintf(m.hash, sizeof m.hash, "%s", a->hash);
            return send_msg(sock, MSG_CACHE_MISS, &m, sizeof m);
        }
        bcache_touch(j->src);
    }
    else if(!(a->flags & ASSIGN_PATH_COMMAND)){
        char *abs_path = realpath(a->name, NULL);
        snprintf(j->src, sizeof j->src, "%s", abs_path != NULL ? abs_path : a->name);
        free(abs_path);
    }

    return launch(sock, worker_id, tag, j);
}

int job_binary_arrived(int sock, uint32_t worker_id, char *tag, uint32_t job_id, char *hash){
    for(int i = 0; i < MAX_JOBS; i++){
        RunningJob *j = &jobs[i];
        if(!j->in_use || !j->waiting_binary) continue;
        if(j->job_id != job_id && strcmp(j->cache_hash, hash) != 0) continue;

        //scheduler may have sent a newer version of the file so use the hash it sent
        snprintf(j->cache_hash, sizeof j->cache_hash, "%s", hash);
        bcache_path(j->assign.name, hash, j->src, sizeof j->src);
        bcache_touch(j->src);
        if(launch(sock, worker_id, tag, j) < 0) return -1;
    }
    return 0;
}

int job_binary_failed(int sock, uint32_t worker_id, char *tag, uint32_t job_id){
    for(int i = 0; i < MAX_JOBS; i++){
        RunningJob *j = &jobs[i];
        if(!j->in_use || !j->waiting_binary || j->job_id != job_id) continue;
        log_line(tag, "Job %u FAILED: program transfer failed.", job_id);
        release_job(j);
        return send_update(sock, worker_id, job_id, FAILED, "Program transfer failed (damaged or unstorable file)", 0, 0);
    }
    return 0;
}

int jobs_using_hash(char *hash){
    for(int i = 0; i < MAX_JOBS; i++)
        if(jobs[i].in_use && jobs[i].cache_hash[0] && strcmp(jobs[i].cache_hash, hash) == 0) return 1;
    return 0;
}

void job_checkpoint_restore(char *tag, void *payload, uint32_t len){
    CheckpointMsg *m;
    char *data;
    if(checkpoint_msg_parse(payload, len, &m, &data) < 0){
        log_line(tag, "Ignoring a malformed checkpoint from the scheduler.");
        return;
    }

    int slot = -1;
    for(int i = 0; i < MAX_JOBS && slot < 0; i++)
        if(pending[i].used && pending[i].job_id == m->job_id) slot = i;
    for(int i = 0; i < MAX_JOBS && slot < 0; i++)
        if(!pending[i].used) slot = i;
    if(slot < 0){                       //table full of stale entries so drop oldest
        slot = 0;
    }

    free(pending[slot].data);
    pending[slot].data = NULL;
    pending[slot].size = 0;
    if(m->size > 0){
        pending[slot].data = malloc(m->size);
        if(pending[slot].data == NULL){
            pending[slot].used = 0;
            return;
        }
        memcpy(pending[slot].data, data, m->size);
        pending[slot].size = m->size;
    }
    pending[slot].used = 1;
    pending[slot].job_id = m->job_id;
    log_line(tag, "Job %u: checkpoint #%u (%u bytes) received, restoring it at start.", m->job_id, m->seq, m->size);
}

//sends job's state file if its new, rets -1 if conn breaks
static int send_checkpoint(int sock, char *tag, RunningJob *j){
    char *data;
    uint32_t size;
    int r = checkpoint_poll(j->ckpt_dir, &j->watch, &data, &size);
    if(r < 0){
        if(!j->ckpt_warned){
            log_line(tag, "Job %u: its checkpoint file is unreadable or over %d bytes, skipping it.", j->job_id, MAX_CHECKPOINT_BYTES);
            j->ckpt_warned = 1;
        }
        return 0;
    }
    if(r == 0) return 0;

    uint32_t len;
    void *msg = checkpoint_msg_build(j->job_id, 0, data, size, &len);
    free(data);
    if(msg == NULL) return 0;
    int rc = send_msg(sock, MSG_CHECKPOINT, msg, len);
    free(msg);
    if(rc == 0) log_line(tag, "Job %u: checkpoint sent (%u bytes)", j->job_id, size);
    return rc;
}

static void sample_job(RunningJob *j){
    telemetry_read(j->pid, &j->tel);
}

int jobs_tick(int sock, uint32_t worker_id, char *tag){
    static long long next_output_poll = 0;
    long long now = now_ms();
    int poll_output = (now >= next_output_poll);
    if(poll_output) next_output_poll = now + JOB_OUTPUT_POLL;

    static long long next_ckpt_poll = 0;
    int poll_ckpt = (now >= next_ckpt_poll);
    if(poll_ckpt) next_ckpt_poll = now + CHECKPOINT_POLL;

    for(int i = 0; i < MAX_JOBS; i++){
        RunningJob *j = &jobs[i];
        if(!j->in_use) continue;

        if(j->waiting_binary){
            if(j->killed_by_cancel || j->killed_by_migrate){
                char *why = !j->killed_by_cancel ? "Stopped for migration" : j->killed_by_preempt ? "Preempted by a priority 1 job" : "Cancelled by scheduler";
                log_line(tag, "Job %u CANCELLED (never started)", j->job_id);
                release_job(j);
                if(send_update(sock, worker_id, j->job_id, CANCELLED, why, 0, 0) < 0) return -1;
            }
            continue;
        }

        if(!j->killed_by_timer && now - j->start_ms >= (long long)j->time_sec * 1000){
            log_line(tag, "Job %u passed its %us time limit, killing it.", j->job_id, j->time_sec);
            kill(-j->pid, SIGKILL);                 //kill whole process grp
            j->killed_by_timer = 1;
        }

        if(j->killed_by_migrate && j->migrate_kill_ms > 0 && now >= j->migrate_kill_ms){
            log_line(tag, "Job %u ignored SIGTERM for %ds, killing it.", j->job_id, MIGRATE_KILL_DELAY);
            kill(-j->pid, SIGKILL);
            j->migrate_kill_ms = 0;
        }

        int status = 0;
        struct rusage ru;
        memset(&ru, 0, sizeof ru);
        pid_t r = wait4(j->pid, &status, WNOHANG, &ru);
        if(r == 0){
            if(poll_output){
                sample_job(j);
                if(!j->killed_by_memory && (uint64_t)j->tel.rss_kb > (uint64_t)j->assign.ram_mb * 1024){
                    log_line(tag, "Job %u uses %uMB, over its %uMB limit, killing it.", j->job_id, j->tel.rss_kb / 1024, j->assign.ram_mb);
                    kill(-j->pid, SIGKILL);
                    j->killed_by_memory = 1;
                }
                if(output_send_new(sock, j->job_id, &j->out_offset, MAX_OUTPUT_PER_TICK) < 0) return -1;
            }
            if(poll_ckpt && send_checkpoint(sock, tag, j) < 0) return -1;
            continue;
        }

        //send remaining output before final job update
        kill(-j->pid, SIGKILL);             //stop any child processes left behind
        int rc = output_send_new(sock, j->job_id, &j->out_offset, 0);
        if(rc == 0) rc = send_checkpoint(sock, tag, j);      //last checkpoint before final update

        uint32_t state;
        char reason[MAX_REASON];
        if(r < 0){
            state = FAILED;
            snprintf(reason, sizeof reason, "Lost track of the job process");
        }
        else describe_exit(j, status, &state, reason, sizeof reason);

        if(state == COMPLETED) log_line(tag, "Job %u COMPLETED", j->job_id);
        else if(state == FAILED) log_line(tag, "Job %u FAILED: %s", j->job_id, reason);

        uint32_t peak_kb = (uint32_t)ru.ru_maxrss;          //kb on linux
        if(j->tel.peak_rss_kb > peak_kb) peak_kb = j->tel.peak_rss_kb;
        uint32_t cpu_ms = (uint32_t)(ru.ru_utime.tv_sec * 1000 + ru.ru_utime.tv_usec / 1000 + ru.ru_stime.tv_sec * 1000 + ru.ru_stime.tv_usec / 1000);

        if(state == CANCELLED) log_line(tag, "Job %u CANCELLED", j->job_id);
        sandbox_remove_dir(j->job_id);                      //before the update, a requeued job can start in this folder right after it
        if(rc == 0) rc = send_update(sock, worker_id, j->job_id, state, reason, peak_kb, cpu_ms);

        release_job(j);
        if(rc < 0) return -1;
    }
    return 0;
}

uint32_t jobs_running(void){
    uint32_t n = 0;
    for(int i = 0; i < MAX_JOBS; i++)
        if(jobs[i].in_use) n++;
    return n;
}

int jobs_kill_all(void){
    int killed = 0;
    for(int i = 0; i < MAX_JOBS; i++){
        if(!jobs[i].in_use) continue;
        if(jobs[i].pid > 0){
            kill(-jobs[i].pid, SIGKILL);
            waitpid(jobs[i].pid, NULL, 0);      //reap process to avoid zombie
            sandbox_remove_dir(jobs[i].job_id);
        }
        release_job(&jobs[i]);
        killed++;
    }
    for(int i = 0; i < MAX_JOBS; i++){
        free(pending[i].data);
        pending[i].data = NULL;
        pending[i].used = 0;
    }
    return killed;
}

int jobs_fill_telemetry(JobTelemetry *out, int max){
    int n = 0;
    for(int i = 0; i < MAX_JOBS && n < max; i++){
        if(!jobs[i].in_use) continue;
        out[n] = jobs[i].tel;
        out[n].job_id = jobs[i].job_id;
        n++;
    }
    return n;
}

//cancel beats preempt, preempt beats migrate
static int stop_job(char *tag, uint32_t job_id, int preempt){
    for(int i = 0; i < MAX_JOBS; i++){
        if(!jobs[i].in_use || jobs[i].job_id != job_id) continue;
        if(preempt && jobs[i].killed_by_cancel && !jobs[i].killed_by_preempt){
            log_line(tag, "Preempt for Job %u ignored: it is already being cancelled.", job_id);
            return 0;
        }
        log_line(tag, "Job %u %s requested, killing it.", job_id, preempt ? "preemption" : "cancel");
        jobs[i].killed_by_cancel = 1;
        jobs[i].killed_by_preempt = preempt;
        if(jobs[i].pid > 0) kill(-jobs[i].pid, SIGKILL);
        return 1;
    }
    log_line(tag, "%s for Job %u ignored: it is not running here.", preempt ? "Preempt" : "Cancel", job_id);
    return 0;
}

int job_cancel(char *tag, uint32_t job_id){
    return stop_job(tag, job_id, 0);
}

int job_preempt(char *tag, uint32_t job_id){
    return stop_job(tag, job_id, 1);
}

int job_migrate(char *tag, uint32_t job_id){
    for(int i = 0; i < MAX_JOBS; i++){
        RunningJob *j = &jobs[i];
        if(!j->in_use || j->job_id != job_id) continue;
        if(j->killed_by_cancel || j->killed_by_migrate){
            log_line(tag, "Migrate for Job %u ignored: it is already being stopped.", job_id);
            return 0;
        }
        log_line(tag, "Job %u migration requested, sending SIGTERM.", job_id);
        j->killed_by_migrate = 1;
        j->migrate_kill_ms = now_ms() + (long long)MIGRATE_KILL_DELAY * 1000;
        if(j->pid > 0) kill(-j->pid, SIGTERM);
        return 1;
    }
    log_line(tag, "Migrate for Job %u ignored: it is not running here.", job_id);
    return 0;
}

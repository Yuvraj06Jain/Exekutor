#define _GNU_SOURCE                 //enables nftw()
#include <errno.h>
#include <ftw.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "common/log.h"
#include "worker/sandbox.h"

#define OUTPUT_LIMIT_MB 64          //max output file size
#define NPROC_LIMIT 64              //shared process limit for jobs running as nobody

static int dropped_to_nobody = 0;   //set after successful setuid

int sandbox_check_privileges(void){
    if(geteuid() == 0) return 1;
    log_line("WORKER", "Warning: not running as root. Jobs will run WITHOUT privilege dropping " "(start the worker with sudo).");
    return 0;
}

//looks up unprivileged nobody user
static struct passwd *find_nobody(uint32_t job_id){
    struct passwd *pw = getpwnam("nobody");
    if(pw == NULL) log_line("WORKER", "Job %u: user 'nobody' not found.", job_id);
    return pw;
}

void sandbox_dir_path(uint32_t job_id, char *buf, size_t n){
    snprintf(buf, n, "/tmp/osn_job_%u", job_id);
}

//creates job dir, reusing it if it alr exists
int sandbox_create_dir(uint32_t job_id){
    char path[64];
    sandbox_dir_path(job_id, path, sizeof path);

    if(mkdir(path, 0755) < 0 && errno != EEXIST){
        log_line("WORKER", "Job %u: cannot create %s: %s", job_id, path, strerror(errno));
        return -1;
    }

    //root gives dir to nobody otherwise ownership stays unchanged
    if(geteuid() == 0){
        struct passwd *pw = find_nobody(job_id);
        if(pw == NULL) return -1;
        if(chown(path, pw->pw_uid, pw->pw_gid) < 0){
            log_line("WORKER", "Job %u: cannot give %s to nobody: %s", job_id, path, strerror(errno));
            return -1;
        }
    }
    return 0;
}

//creates and enters job dir
int sandbox_make_dir(uint32_t job_id){
    char path[64];
    sandbox_dir_path(job_id, path, sizeof path);

    if(sandbox_create_dir(job_id) < 0) return -1;
    if(chdir(path) < 0){
        log_line("WORKER", "Job %u: cannot enter %s: %s", job_id, path, strerror(errno));
        return -1;
    }
    return 0;
}

//drop grps before switching users since setuid removes root privileges
int sandbox_drop_privileges(uint32_t job_id){
    if(geteuid() != 0) return 0;    //alr unprivileged

    struct passwd *pw = find_nobody(job_id);
    if(pw == NULL) return -1;

    if(setgroups(0, NULL) < 0 || setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0){
        log_line("WORKER", "Job %u: cannot switch to nobody: %s. Not running the job.", job_id, strerror(errno));
        return -1;
    }
    dropped_to_nobody = 1;
    return 0;
}

//set both limits so job cannot raise them later
static int set_limit(uint32_t job_id, int resource, char *what, rlim_t value){
    struct rlimit rl = { value, value };
    if(setrlimit(resource, &rl) < 0){
        log_line("WORKER", "Job %u: cannot set the %s limit: %s", job_id, what, strerror(errno));
        return -1;
    }
    return 0;
}

//apply cpu, memory and process limits sent by scheduler
int sandbox_set_limits(uint32_t job_id, uint32_t time_sec, uint32_t ram_mb){
    //kernel kills the job when it reaches its cpu time limit
    if(set_limit(job_id, RLIMIT_CPU, "CPU time", time_sec) < 0) return -1;

    rlim_t bytes = (rlim_t)ram_mb * 2 * 1024ULL * 1024ULL;  //address space backstop, worker kills at ram resident
    if(set_limit(job_id, RLIMIT_AS, "memory", bytes) < 0) return -1;

    if(dropped_to_nobody){                                  //RLIMIT_NPROC is per user so only apply it when running as nobody
        if(set_limit(job_id, RLIMIT_NPROC, "process count", NPROC_LIMIT) < 0) return -1;
    }

    //prevent large output files from filling up /tmp
    if(set_limit(job_id, RLIMIT_FSIZE, "output size", (rlim_t)OUTPUT_LIMIT_MB * 1024ULL * 1024ULL) < 0) return -1;
    return 0;
}

static int remove_entry(const char *path, const struct stat *sb, int type, struct FTW *ftw){
    (void)sb; (void)type; (void)ftw;
    remove(path);                                           //removes files and dirs
    return 0;
}

void sandbox_remove_dir(uint32_t job_id){
    char path[64];
    sandbox_dir_path(job_id, path, sizeof path);

    struct stat st;
    if(lstat(path, &st) < 0 || !S_ISDIR(st.st_mode)) return; //leave missing paths and non dirs

    nftw(path, remove_entry, 16, FTW_DEPTH | FTW_PHYS); //remove contents before dir
}
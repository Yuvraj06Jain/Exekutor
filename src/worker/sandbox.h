#ifndef WORKER_SANDBOX_H
#define WORKER_SANDBOX_H

#include <stdint.h>

//exit code child uses when its sandbox setup fails ie job never started
#define SANDBOX_FAIL_EXIT 125

//logs if the worker is not root, jobs then run w/o privilege dropping
int sandbox_check_privileges(void);

//creates /tmp/osn_job_<id> and gives it to nobody, run by parent before fork
int sandbox_create_dir(uint32_t job_id);

//run in the child process before execvp
int sandbox_make_dir(uint32_t job_id);         // /tmp/osn_job_<id>, chdir into it, chown to nobody
int sandbox_drop_privileges(uint32_t job_id);  //setgid then setuid to nobody

int sandbox_set_limits(uint32_t job_id, uint32_t time_sec, uint32_t ram_mb);

//used by the parent worker
void sandbox_dir_path(uint32_t job_id, char *buf, size_t n); // /tmp/osn_job_<id>
void sandbox_remove_dir(uint32_t job_id);                    //deletes that dir and everything in it

#endif
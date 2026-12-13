#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>

#include "common/types.h"
#include "worker/diagnose.h"
#include "worker/sandbox.h"

static struct{
    int sig;
    char *text;
}signal_text[] = {
    { SIGSEGV, "Crashed: segmentation fault (invalid memory access)" },
    { SIGBUS,  "Crashed: bus error (bad memory access)" },
    { SIGFPE,  "Crashed: arithmetic error (such as divide by zero)" },
    { SIGILL,  "Crashed: illegal instruction" },
    { SIGABRT, "Aborted: the program called abort() or an assertion failed" },
    { SIGXCPU, "CPU time limit exceeded" },
    { SIGXFSZ, "Output file size limit exceeded" },
    { SIGPIPE, "Broken pipe" },
    { SIGKILL, "Killed" },
    { SIGTERM, "Terminated" },
};

static void exit_code_reason(int code, char *reason, size_t n){
    if(code == SANDBOX_FAIL_EXIT) snprintf(reason, n, "Job sandbox setup failed (see the worker log)");
    else if(code == 126) snprintf(reason, n, "Command found but could not be run (exit code 126)");
    else if(code == 127) snprintf(reason, n, "Command not found (exit code 127)");
    else if(code > 128 && code <= 128 + 64) snprintf(reason, n, "Exited with code %d (a shell reports this when a program died from signal %d)", code, code - 128);
    else snprintf(reason, n, "Exited with code %d", code);
}

uint32_t diagnose_status(int status, char *reason, size_t n){
    reason[0] = '\0';

    if(WIFEXITED(status)){
        if(WEXITSTATUS(status) == 0) return COMPLETED;
        exit_code_reason(WEXITSTATUS(status), reason, n);
        return FAILED;
    }

    if(WIFSIGNALED(status)){
        int sig = WTERMSIG(status);
        for(size_t i = 0; i < sizeof signal_text / sizeof signal_text[0]; i++){
            if(signal_text[i].sig == sig){
                snprintf(reason, n, "%s (signal %d)", signal_text[i].text, sig);
                return FAILED;
            }
        }
        snprintf(reason, n, "Terminated by signal %d (%s)", sig, strsignal(sig));
        return FAILED;
    }

    snprintf(reason, n, "Unknown exit status");
    return FAILED;
}

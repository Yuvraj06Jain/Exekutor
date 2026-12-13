#ifndef WORKER_DIAGNOSE_H
#define WORKER_DIAGNOSE_H

#include <stddef.h>
#include <stdint.h>

//turns a waitpid status into completed/failed and writes the reason 
uint32_t diagnose_status(int status, char *reason, size_t n);

#endif

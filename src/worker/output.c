#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include "common/net.h"
#include "common/protocol.h"
#include "worker/output.h"
#include "worker/sandbox.h"

#define CHUNK 16384             //bytes of output per msg

int output_send_new(int sock, uint32_t job_id, off_t *offset, size_t max_bytes){
    char dir[64], file[96];
    sandbox_dir_path(job_id, dir, sizeof dir);
    snprintf(file, sizeof file, "%s/output.log", dir);

    int fd = open(file, O_RDONLY);
    if(fd < 0) return 0;        //job hasnt created its op file

    //1 msg=a JobOutputMsg header followed by raw bytes
    static union{
        JobOutputMsg hdr;
        char bytes[sizeof(JobOutputMsg) + CHUNK];
    }msg;

    size_t sent = 0;
    int rc = 0;
    while(max_bytes == 0 || sent < max_bytes){
        ssize_t n = pread(fd, msg.bytes + sizeof(JobOutputMsg), CHUNK, *offset);
        if(n <= 0) break;              //nothing new

        msg.hdr.job_id = job_id;
        msg.hdr.len = (uint32_t)n;
        if(send_msg(sock, MSG_JOB_OUTPUT, msg.bytes, (uint32_t)(sizeof(JobOutputMsg) + n)) < 0){
            rc = -1;
            break;
        }
        *offset += n;
        sent += (size_t)n;
    }
    close(fd);
    return rc;
}
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/fileutil.h"
#include "common/net.h"
#include "common/types.h"

int file_read_all(char *path, uint32_t max_size, char **data, uint32_t *size){
    *data = NULL;
    *size = 0;

    int fd = open(path, O_RDONLY);
    if(fd < 0){
        return -1;
    }

    struct stat st;
    if(fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > (off_t)max_size){
        close(fd);
        return -1;
    }

    uint32_t n = (uint32_t)st.st_size;
    char *buf = malloc(n > 0 ? n : 1);
    if(buf == NULL){
        close(fd);
        return -1;
    }

    if(n > 0 && read_all(fd, buf, n) < 0){
        free(buf);
        close(fd);
        return -1;
    }
    close(fd);

    *data = buf;
    *size = n;
    return 0;
}

int file_write_atomic(char *path, void *data, uint32_t size, mode_t mode){
    char tmp[PATH_MAX];
    if(snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp){
        return -1;
    }

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if(fd < 0){
        return -1;
    }

    int ok = 1;
    if(size > 0 && write_all(fd, data, size) < 0){
        ok = 0;
    }
    // umask may have cleared some bits
    if(fchmod(fd, mode) < 0){
        ok = 0;
    }
    if(close(fd) < 0){
        ok = 0;
    }

    if(!ok || rename(tmp, path) < 0){
        unlink(tmp);
        return -1;
    }
    return 0;
}

char *path_base_name(char *path){
    char *slash = strrchr(path, '/');
    if(slash == NULL){
        return path;
    }
    return slash + 1;
}

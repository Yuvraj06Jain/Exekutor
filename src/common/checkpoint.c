#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common/checkpoint.h"
#include "common/fileutil.h"
#include "common/net.h"

#ifdef __APPLE__
#define MTIME(st) ((st).st_mtimespec)
#else
#define MTIME(st) ((st).st_mtim)
#endif

static int state_path(char *dir, char *out, size_t n){
    return snprintf(out, n, "%s/%s", dir, CHECKPOINT_FILE) < (int)n ? 0 : -1;
}

static int same_file(CheckpointWatch *w, struct stat *st){
    return w->seen && w->dev == st->st_dev && w->ino == st->st_ino && w->size == st->st_size
        && w->sec == MTIME(*st).tv_sec && w->nsec == MTIME(*st).tv_nsec;
}

static void remember(CheckpointWatch *w, struct stat *st){
    w->seen = 1;
    w->dev = st->st_dev;
    w->ino = st->st_ino;
    w->size = st->st_size;
    w->sec = MTIME(*st).tv_sec;
    w->nsec = MTIME(*st).tv_nsec;
}

// the job owns this folder: never follow a link or block on a fifo it put there
static int open_state(char *dir){
    char path[PATH_MAX];
    if(state_path(dir, path, sizeof path) < 0)
        return -1;
    return open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
}

void checkpoint_dir_path(char *job_dir, char *out, size_t n){
    snprintf(out, n, "%s/%s", job_dir, CHECKPOINT_SUBDIR);
}

int checkpoint_setup_dir(char *dir, void *data, uint32_t size){
    char path[PATH_MAX];
    if(state_path(dir, path, sizeof path) < 0)
        return -1;
    if(mkdir(dir, 0755) < 0 && errno != EEXIST)
        return -1;

    if(size > 0){
        if(file_write_atomic(path, data, size, 0644) < 0)
            return -1;
    }
    else if(unlink(path) < 0 && errno != ENOENT){
        return -1;
    }

    if(geteuid() != 0)
        return 0;
    struct passwd *pw = getpwnam("nobody");
    if(pw == NULL || chown(dir, pw->pw_uid, pw->pw_gid) < 0)
        return -1;
    if(size > 0 && chown(path, pw->pw_uid, pw->pw_gid) < 0)
        return -1;
    return 0;
}

void checkpoint_watch_init(char *dir, CheckpointWatch *w){
    memset(w, 0, sizeof *w);
    int fd = open_state(dir);
    if(fd < 0)
        return;
    struct stat st;
    if(fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
        remember(w, &st);
    close(fd);
}

int checkpoint_poll(char *dir, CheckpointWatch *w, char **data, uint32_t *size){
    *data = NULL;
    *size = 0;

    struct stat st;
    int fd = open_state(dir);
    if(fd < 0){
        char path[PATH_MAX];
        if(errno == ENOENT || state_path(dir, path, sizeof path) < 0 || lstat(path, &st) < 0)
            return 0;
        if(same_file(w, &st))
            return 0;
        remember(w, &st);
        return -1;
    }

    if(fstat(fd, &st) < 0){
        close(fd);
        return -1;
    }
    if(same_file(w, &st)){
        close(fd);
        return 0;
    }
    remember(w, &st);
    if(!S_ISREG(st.st_mode) || st.st_size > MAX_CHECKPOINT_BYTES){
        close(fd);
        return -1;
    }

    uint32_t n = (uint32_t)st.st_size;
    char *buf = malloc(n > 0 ? n : 1);
    if(buf == NULL || (n > 0 && read_all(fd, buf, n) < 0)){
        free(buf);
        close(fd);
        return -1;
    }
    close(fd);
    *data = buf;
    *size = n;
    return 1;
}

void *checkpoint_msg_build(uint32_t job_id, uint32_t seq, void *data, uint32_t size, uint32_t *len){
    CheckpointMsg *m = malloc(sizeof *m + size);
    if(m == NULL)
        return NULL;
    m->job_id = job_id;
    m->seq = seq;
    m->size = size;
    if(size > 0)
        memcpy((char *)m + sizeof *m, data, size);
    *len = (uint32_t)(sizeof *m + size);
    return m;
}

int checkpoint_msg_parse(void *payload, uint32_t len, CheckpointMsg **m, char **data){
    if(payload == NULL || len < sizeof(CheckpointMsg))
        return -1;
    CheckpointMsg *h = payload;
    if(h->size > MAX_CHECKPOINT_BYTES || h->size != len - sizeof(CheckpointMsg))
        return -1;
    *m = h;
    *data = (char *)payload + sizeof(CheckpointMsg);
    return 0;
}

int checkpoint_store(Job *j, void *data, uint32_t size){
    if(size > MAX_CHECKPOINT_BYTES)
        return -1;
    char *copy = malloc(size > 0 ? size : 1);
    if(copy == NULL)
        return -1;
    if(size > 0)
        memcpy(copy, data, size);
    free(j->ckpt_data);
    j->ckpt_data = copy;
    j->ckpt_size = size;
    j->ckpt_seq++;
    j->ckpt_time = time(NULL);
    return 0;
}

void *checkpoint_restore_msg(Job *j, uint32_t *len){
    if(j->ckpt_seq == 0 || j->ckpt_data == NULL)
        return NULL;
    return checkpoint_msg_build(j->id, j->ckpt_seq, j->ckpt_data, j->ckpt_size, len);
}

void checkpoint_release(Job *j){
    free(j->ckpt_data);
    j->ckpt_data = NULL;
}

void checkpoint_describe(Job *j, time_t now, char *buf, size_t n){
    if(j->ckpt_seq == 0){
        snprintf(buf, n, "none");
        return;
    }
    long age = (long)(now - j->ckpt_time);
    if(age < 0)
        age = 0;
    if(age < 60)
        snprintf(buf, n, "#%u, %u bytes, %lds old", j->ckpt_seq, j->ckpt_size, age);
    else
        snprintf(buf, n, "#%u, %u bytes, %ldm %lds old", j->ckpt_seq, j->ckpt_size, age / 60, age % 60);
}

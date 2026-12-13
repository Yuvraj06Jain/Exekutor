#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "client.h"
#include "common/net.h"
#include "common/protocol.h"

// one row per numeric flag
typedef struct {
    char *name;
    uint32_t *target;
    int required;
    uint32_t min;
    uint32_t max;
    int seen;
} NumFlag;

static int parse_deps(char *list, JobSpec *spec){
    char copy[1024];
    if(strlen(list) >= sizeof copy){
        printf("[Client] The -depends-on list is too long.\n");
        return -1;
    }
    snprintf(copy, sizeof copy, "%s", list);

    char *p = copy;
    while(1){
        char *comma = strchr(p, ',');
        if(comma != NULL)
            *comma = '\0';

        if(spec->dep_count >= MAX_DEPENDS){
            printf("[Client] -depends-on has too many entries (at most %d).\n", MAX_DEPENDS);
            return -1;
        }

        if(p[0] == '\0'){
            printf("[Client] -depends-on has an empty entry (check the commas).\n");
            return -1;
        }

        char *num = p;
        uint32_t is_group = 0;
        if(p[0] == 'g' || p[0] == 'G'){
            is_group = 1;
            num = p + 1;
        }

        uint32_t id;
        if(parse_uint(num, &id) < 0 || id < 1){
            printf("[Client] Bad -depends-on entry '%s'. Use a job id like 7 or a group like g3.\n", p);
            return -1;
        }

        spec->deps[spec->dep_count].is_group = is_group;
        spec->deps[spec->dep_count].id = id;
        spec->dep_count++;

        if(comma == NULL)
            break;
        p = comma + 1;
    }
    return 0;
}

static int resolve_binary(char *given, char *out, size_t out_size){
    if(strchr(given, '/') == NULL){
        if(strlen(given) >= out_size){
            printf("[Client] Command name is too long.\n");
            return -1;
        }
        snprintf(out, out_size, "%s", given);
        return 0;
    }

    if(access(given, F_OK) != 0){
        printf("[Client] Cannot find file '%s'.\n", given);
        return -1;
    }
    if(access(given, X_OK) != 0){
        printf("[Client] '%s' is not executable (try chmod +x).\n", given);
        return -1;
    }
    if(strlen(given) >= out_size){
        printf("[Client] Path is too long (max %d characters).\n", MAX_PATH_LEN - 1);
        return -1;
    }

    // sent as typed, the scheduler looks it up from its own folder
    snprintf(out, out_size, "%s", given);
    return 0;
}

// args[0] = "submit", args[1] = binary, rest = flags
int cmd_submit(Client *c, char **args, int n){
    if(n < 2){
        printf("Usage: submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n");
        printf("              [-depends-on 1,2,g3] [-group <n>] [-preemptible] [-every <sec>]\n");
        return CMD_OK;
    }

    JobSpec spec;
    memset(&spec, 0, sizeof spec);

    NumFlag flags[] = {
        { "-cores", &spec.cores,   1, 1, 0xFFFFFFFFu, 0 },
        { "-ram",   &spec.ram_mb,  1, 1, 0xFFFFFFFFu, 0 },
        { "-time",  &spec.time_sec,1, 1, 0xFFFFFFFFu, 0 },
        { "-prio",  &spec.prio,    1, 1, 3,           0 },
        { "-gpu",   &spec.gpus,    0, 0, 0xFFFFFFFFu, 0 },
        { "-group", &spec.group_id,  0, 1, 0xFFFFFFFFu, 0 },
        { "-every", &spec.every_sec, 0, 1, 0xFFFFFFFFu, 0 },
    };
    int nflags = (int)(sizeof flags / sizeof flags[0]);

    for(int i = 2; i < n; i++){
        // preemptible takes no value
        if(strcmp(args[i], "-preemptible") == 0){
            if(spec.preemptible){
                printf("[Client] -preemptible was given twice.\n");
                return CMD_OK;
            }
            spec.preemptible = 1;
            continue;
        }

        // depends on takes a list not a number so its not in table
        if(strcmp(args[i], "-depends-on") == 0){
            if(spec.dep_count > 0){
                printf("[Client] -depends-on was given twice.\n");
                return CMD_OK;
            }
            if(i + 1 >= n){
                printf("[Client] -depends-on needs a list like 1,2,g3.\n");
                return CMD_OK;
            }
            if(parse_deps(args[i + 1], &spec) < 0)
                return CMD_OK;
            i++;
            continue;
        }

        NumFlag *f = NULL;
        for(int k = 0; k < nflags; k++){
            if(strcmp(args[i], flags[k].name) == 0)
                f = &flags[k];
        }

        if(f == NULL){
            printf("[Client] Unknown flag '%s'.\n", args[i]);
            return CMD_OK;
        }
        if(f->seen){
            printf("[Client] %s was given twice.\n", f->name);
            return CMD_OK;
        }
        if(i + 1 >= n){
            printf("[Client] %s needs a value.\n", f->name);
            return CMD_OK;
        }

        uint32_t value;
        if(parse_uint(args[i + 1], &value) < 0){
            printf("[Client] %s needs a whole number, got '%s'.\n", f->name, args[i + 1]);
            return CMD_OK;
        }
        if(value < f->min || value > f->max){
            if(f->max == 0xFFFFFFFFu)
                printf("[Client] %s must be at least %u.\n", f->name, f->min);
            else
                printf("[Client] %s must be between %u and %u.\n", f->name, f->min, f->max);
            return CMD_OK;
        }

        *f->target = value;
        f->seen = 1;
        i++;
    }

    int missing = 0;
    for(int k = 0; k < nflags; k++){
        if(flags[k].required && !flags[k].seen){
            if(!missing)
                printf("[Client] Missing required flag(s):");
            printf(" %s", flags[k].name);
            missing = 1;
        }
    }
    if(missing){
        printf("\n");
        return CMD_OK;
    }

    if(spec.every_sec > 0 && spec.dep_count > 0){
        printf("[Client] -every cannot be combined with -depends-on.\n");
        return CMD_OK;
    }

    if(resolve_binary(args[1], spec.binary, sizeof spec.binary) < 0)
        return CMD_OK;

    if(send_msg(c->sock, MSG_SUBMIT, &spec, sizeof spec) < 0)
        return CMD_LOST;

    c->pending = PENDING_SUBMIT;
    return CMD_OK;
}
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "client.h"
#include "common/discovery.h"
#include "common/net.h"

// give up waiting for a reply after this long so prompt always comes back
#define REPLY_TIMEOUT_MS 5000

static void print_usage(void){
    printf("Usage: ./client [<scheduler_ip> <scheduler_port>] [-user <username>] [-discovery-port <port>]\n");
}

static int parse_port(char *s, int *out){
    uint32_t v;
    if(parse_uint(s, &v) < 0 || v < 1 || v > 65535)
        return -1;
    *out = (int)v;
    return 0;
}

// ip and port are an optional fallback and must come as a pair
static int parse_args(int argc, char **argv, Client *c, char *user_arg){
    char *positional[2];
    int npos = 0;

    for(int i = 1; i < argc; i++){
        if(strcmp(argv[i], "-user") == 0){
            if(i + 1 >= argc)
                return -1;
            snprintf(user_arg, MAX_USERNAME + 1 + 64, "%s", argv[++i]);
        }
        else if(strcmp(argv[i], "-discovery-port") == 0){
            if(i + 1 >= argc || parse_port(argv[++i], &c->discovery_port) < 0)
                return -1;
        }
        else if(argv[i][0] == '-'){
            return -1;
        }
        else{
            if(npos >= 2)
                return -1;
            positional[npos++] = argv[i];
        }
    }

    if(npos == 1)
        return -1;

    if(npos == 2){
        c->has_fallback = 1;
        snprintf(c->fallback_ip, sizeof c->fallback_ip, "%s", positional[0]);
        if(parse_port(positional[1], &c->fallback_port) < 0)
            return -1;
    }
    return 0;
}

int main(int argc, char **argv){
    Client c;
    memset(&c, 0, sizeof c);
    c.sock = -1;
    c.discovery_port = DEFAULT_DISCOVERY_PORT;

    char user_arg[MAX_USERNAME + 1 + 64] = "";

    if(parse_args(argc, argv, &c, user_arg) < 0){
        print_usage();
        return 1;
    }

    // a dead socket should make write() fail, not kill the client
    signal(SIGPIPE, SIG_IGN);

    // unbuffered stdin so poll() on fd 0 stays accurate
    setvbuf(stdin, NULL, _IONBF, 0);

    discovery_set_log_tag("CLIENT");

    if(client_connect(&c) < 0){
        fprintf(stderr, "[Client] Could not reach a scheduler. Exiting.\n");
        return 1;
    }

    // -user skips the prompt if the name is valid
    if(user_arg[0] != '\0' && username_is_valid(user_arg)){
        memcpy(c.user, user_arg, strlen(user_arg) + 1);
        printf("Username: %s\n", c.user);
    }
    else{
        if(user_arg[0] != '\0')
            printf("Invalid -user name. Use 1 to %d letters, digits, '_', '-' or '.'.\n", MAX_USERNAME);
        if(login_ask_username(c.user) < 0)
            return 1;
    }

    if(login_send(&c) < 0){
        fprintf(stderr, "[Client] Could not send the username. Exiting.\n");
        return 1;
    }
    printf("Logged in as %s.\n", c.user);

    int show_prompt = 1;

    while(1){
        // Ctrl+C during logs -f then ask the scheduler to stop the stream
        if(logs_check_interrupt(&c) < 0){
            if(client_reconnect(&c) < 0)
                break;
            show_prompt = 1;
        }

        // prompt stays hidden while waiting for a reply
        if(show_prompt && c.pending == PENDING_NONE){
            printf("client> ");
            fflush(stdout);
            show_prompt = 0;
        }

        // watch keyboard and scheduler, fd -1 makes poll skip the keyboard while waiting
        struct pollfd fds[2];
        fds[0].fd = (c.pending == PENDING_NONE) ? STDIN_FILENO : -1;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = c.sock;
        fds[1].events = POLLIN;
        fds[1].revents = 0;

        // while following logs  wake up often so a Ctrl+C flag is never missed
        int timeout = REPLY_TIMEOUT_MS;
        if(c.pending == PENDING_NONE)
            timeout = -1;
        else if(logs_following(&c))
            timeout = 200;
        int ready = poll(fds, 2, timeout);

        if(ready < 0){
            if(errno == EINTR)
                continue;
            perror("poll");
            break;
        }

        if(ready == 0){
            if(logs_following(&c))
                continue;
            printf("[Client] No reply from the scheduler.\n");
            logs_finish(&c);
            show_prompt = 1;
            continue;
        }

        // scheduler sent something or closed the connection
        if(fds[1].revents & (POLLIN | POLLHUP | POLLERR)){
            if(handle_server_message(&c) < 0){
                if(client_reconnect(&c) < 0)
                    break;
            }
            show_prompt = 1;
        }

        // user pressed Enter
        if(fds[0].fd >= 0 && (fds[0].revents & (POLLIN | POLLHUP))){
            char line[2048];
            if(fgets(line, sizeof line, stdin) == NULL)
                break;

            line[strcspn(line, "\r\n")] = '\0';

            int rc = run_command(&c, line);
            if(rc == CMD_QUIT)
                break;
            if(rc == CMD_LOST){
                printf("[Client] That command was not sent.\n");
                if(client_reconnect(&c) < 0)
                    break;
            }
            show_prompt = 1;
        }
    }

    if(c.sock >= 0)
        close(c.sock);
    return 0;
}
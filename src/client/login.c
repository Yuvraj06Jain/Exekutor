#include <stdio.h>
#include <string.h>
#include "client.h"
#include "common/net.h"
#include "common/protocol.h"

int username_is_valid(char *name){
    size_t len = strlen(name);
    if(len < 1 || len > MAX_USERNAME)
        return 0;

    for(size_t i = 0; i < len; i++){
        char ch = name[i];
        int ok = (ch >= 'a' && ch <= 'z') ||
                 (ch >= 'A' && ch <= 'Z') ||
                 (ch >= '0' && ch <= '9') ||
                 ch == '_' || ch == '-' || ch == '.';
        if(!ok)
            return 0;
    }
    return 1;
}

// asks until valid, -1 if stdin is closed
int login_ask_username(char *out){
    char line[256];

    while(1){
        printf("Username: ");
        fflush(stdout);

        if(fgets(line, sizeof line, stdin) == NULL)
            return -1;

        line[strcspn(line, "\r\n")] = '\0';

        if(username_is_valid(line)){
            memcpy(out, line, strlen(line) + 1);
            return 0;
        }
        printf("Invalid username. Use 1 to %d letters, digits, '_', '-' or '.'.\n", MAX_USERNAME);
    }
}

int login_send(Client *c){
    ClientLoginMsg msg;
    memset(&msg, 0, sizeof msg);
    snprintf(msg.username, sizeof msg.username, "%s", c->user);

    return send_msg(c->sock, MSG_CLIENT_LOGIN, &msg, sizeof msg);
}
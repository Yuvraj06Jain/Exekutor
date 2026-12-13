#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>

#include "common/hash.h"

typedef struct{
    uint32_t h[5];
    uint64_t total_bytes;
    unsigned char block[64];
    size_t block_len;
}Sha1Ctx;

static uint32_t rotl(uint32_t x, int n){
    return (x << n) | (x >> (32 - n));
}

// mixes one 64 byte block into the state
static void sha1_block(uint32_t h[5], unsigned char *p){
    uint32_t w[80];

    for(int i = 0; i < 16; i++){
        w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16)
             | ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
    }
    for(int i = 16; i < 80; i++){
        w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = h[0];
    uint32_t b = h[1];
    uint32_t c = h[2];
    uint32_t d = h[3];
    uint32_t e = h[4];

    for(int i = 0; i < 80; i++){
        uint32_t f;
        uint32_t k;
        if(i < 20){
            f = (b & c) | (~b & d);
            k = 0x5A827999;
        }
        else if(i < 40){
            f = b ^ c ^ d;
            k = 0x6ED9EBA1;
        }
        else if(i < 60){
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDC;
        }
        else{
            f = b ^ c ^ d;
            k = 0xCA62C1D6;
        }

        uint32_t temp = rotl(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotl(b, 30);
        b = a;
        a = temp;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

static void sha1_init(Sha1Ctx *ctx){
    ctx->h[0] = 0x67452301;
    ctx->h[1] = 0xEFCDAB89;
    ctx->h[2] = 0x98BADCFE;
    ctx->h[3] = 0x10325476;
    ctx->h[4] = 0xC3D2E1F0;
    ctx->total_bytes = 0;
    ctx->block_len = 0;
}

static void sha1_update(Sha1Ctx *ctx, unsigned char *data, size_t len){
    ctx->total_bytes += len;
    for(size_t i = 0; i < len; i++){
        ctx->block[ctx->block_len] = data[i];
        ctx->block_len++;
        if(ctx->block_len == 64){
            sha1_block(ctx->h, ctx->block);
            ctx->block_len = 0;
        }
    }
}

// padding: 0x80, zeros, then the length in bits (big endian) in the last 8 bytes
static void sha1_final(Sha1Ctx *ctx, char *out){
    uint64_t bits = ctx->total_bytes * 8;

    ctx->block[ctx->block_len] = 0x80;
    ctx->block_len++;
    if(ctx->block_len > 56){
        while(ctx->block_len < 64){
            ctx->block[ctx->block_len] = 0;
            ctx->block_len++;
        }
        sha1_block(ctx->h, ctx->block);
        ctx->block_len = 0;
    }
    while(ctx->block_len < 56){
        ctx->block[ctx->block_len] = 0;
        ctx->block_len++;
    }

    for(int i = 0; i < 8; i++){
        ctx->block[56 + i] = (unsigned char)(bits >> (56 - 8 * i));
    }
    sha1_block(ctx->h, ctx->block);

    snprintf(out, HASH_STR_LEN, "%08x%08x%08x%08x%08x",
             ctx->h[0], ctx->h[1], ctx->h[2], ctx->h[3], ctx->h[4]);
}

void sha1_buffer(void *data, size_t len, char *out){
    Sha1Ctx ctx;
    sha1_init(&ctx);
    sha1_update(&ctx, data, len);
    sha1_final(&ctx, out);
}

int sha1_file(char *path, char *out){
    out[0] = '\0';

    int fd = open(path, O_RDONLY);
    if(fd < 0){
        return -1;
    }

    Sha1Ctx ctx;
    sha1_init(&ctx);

    unsigned char buf[8192];
    ssize_t r;
    while(1){
        r = read(fd, buf, sizeof buf);
        if(r < 0 && errno == EINTR){
            continue;
        }
        if(r <= 0){
            break;
        }
        sha1_update(&ctx, buf, (size_t)r);
    }
    close(fd);

    if(r < 0){
        return -1;
    }
    sha1_final(&ctx, out);
    return 0;
}

#pragma once

#include <stddef.h>

#include "cache.h"

#define PENDING_MAX 8

enum req_state
{
    REQ_NEW,
    REQ_WAIT_SLOT,
    REQ_LOADING,
    REQ_DONE,
    REQ_ERROR,
};

// request by a reader
struct provider_req
{
    int block_id;
    size_t off;
    size_t len;
    unsigned char *dst;
    enum req_state state;
    int slot;
};

struct provider
{
    int fd;
    struct cache *c;
    // todo: array is not good as we don't want to care about which place in array to put new req. should we use intrusive a linked list?
    struct provider_req *pending[PENDING_MAX];
    int n_pending;
};

int provider_fake_init(struct provider *p, struct cache *c, const char *path);
// int provider_init(struct provider *p, struct cache *c);
void provider_destroy(struct provider *p);

int provider_register_req(struct provider *p, struct provider_req *req);

void provider_poll(struct provider *p);

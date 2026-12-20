#pragma once

#include <stddef.h>

#include "ax/read.h"
#include "ax/tcp.h"
#include "ax/write.h"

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
    tcp_axsock_t sk;
    struct tcp_axwrite_t w;
    struct tcp_axread_t r;
    int connected;
    int reading;
    struct block_msg msg;
    struct cache *c;
    // todo: array is not good as we don't want to care about which place in array to put new req. should we use intrusive a linked list?
    struct provider_req *pending[PENDING_MAX];
    int n_pending;
};

int provider_init(struct provider *p, struct cache *c);
void provider_destroy(struct provider *p);

int provider_register_req(struct provider *p, struct provider_req *req);

void provider_start(struct provider *p);

// callbacks for tcp_axsock_ops (ptr is struct provider *)
void on_connect(void *ptr, int status);
void on_write(void *ptr, ssize_t status);
void on_read(void *ptr, ssize_t status);

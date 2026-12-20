#include <assert.h>
#include <stdio.h>
#include <errno.h>
#include <string.h>

#include "block.h"
#include "provider.h"
#include "cache.h"

#define PORT 8081

int provider_init(struct provider *p, struct cache *c)
{
    memset(p, 0, sizeof(*p));
    p->c = c;

    return 0;
}

void provider_destroy(struct provider *p)
{
}

// registers req
int provider_register_req(struct provider *p, struct provider_req *req)
{
    if (req->off > SLOT_SIZE || req->len > SLOT_SIZE - req->off)
    {
        printf("req range exceeds the block\n");
        return 1;
    }

    for (int i = 0; i < PENDING_MAX; i++)
    {
        if (p->pending[i] == NULL)
        {
            p->pending[i] = req;
            p->n_pending++;
            return 0;
        }
    }
    printf("pending exceeded its limit\n");
    return 1;
}

static void reserve_slot(struct provider *p, struct provider_req *req)
{
    if (req->slot == -1)
        req->slot = cache_reserve_slot(p->c, req->block_id);
}

static void send_req_msg(struct provider *p, struct provider_req *req)
{
    tcp_axwrite_all(&p->w, &req->block_id, sizeof(req->block_id));
    req->state = REQ_LOADING;
}

// 4. if slots are given, starts loading from remote
static void reserve_slot_and_send_msg_req(struct provider *p)
{
    if (!p->connected || !tcp_axwrite_available(&p->w))
        return;

    for (int i = 0; i < PENDING_MAX; i++)
    {
        struct provider_req *req = p->pending[i];
        if (req == NULL)
            continue;

        if (req->state == REQ_WAIT_SLOT)
        {
            reserve_slot(p, req);
            if (req->slot == -1)
            {
                // slot not ready yet
                continue;
            }

            send_req_msg(p, req);
            return;
        }
    }
}

// waits for the next block_msg; it arrives in on_read
static void start_recv_block_msg(struct provider *p)
{
    if (p->connected && !p->reading && p->n_pending > 0)
    {
        p->reading = 1;
        tcp_axread_exact(&p->r, &p->msg, sizeof(p->msg));
    }
}

static void progress(struct provider *p)
{
    reserve_slot_and_send_msg_req(p);
    start_recv_block_msg(p);
}

void on_connect(void *ptr, int status)
{
    struct provider *p = ptr;
    if (status != 0)
    {
        printf("Connection Failed\n");
        return;
    }
    p->connected = 1;
    tcp_reset_axwrite(&p->w, &p->sk);
    tcp_reset_axread(&p->r, &p->sk);
    progress(p);
}

void on_write(void *ptr, ssize_t status)
{
    struct provider *p = ptr;
    int err = tcp_on_axwrite(&p->w, status);
    if (err == EAGAIN)
        return;
    if (err != 0)
    {
        fprintf(stderr, "write: %s\n", strerror(err));
        return;
    }
    progress(p);
}

// starts the registered requests: hits complete here, misses are loaded from remote
void provider_start(struct provider *p)
{
    for (int i = 0; i < PENDING_MAX; i++)
    {
        struct provider_req *req = p->pending[i];
        if (req == NULL)
            continue;

        // 1. if requests from reader exist, asks if cache holds them

        if (req->state == REQ_NEW)
        {
            // should we make this also nonblock?
            int slot_id = cache_locate(p->c, req->block_id);
            {
                if (slot_id == -1)
                {
                    // 2. if cache miss happens, mark as wait
                    req->state = REQ_WAIT_SLOT;
                }
                else
                {
                    // 3. if cache hits, resolves cache and mark requests as done
                    memcpy(req->dst, p->c->slots[slot_id].data + req->off, req->len);
                    req->state = REQ_DONE;
                }
            }
        }

        if (req->state == REQ_DONE || req->state == REQ_ERROR)
        {
            p->pending[i] = NULL;
            p->n_pending--;
        }
    }

    progress(p);
}

static void complete_req(struct provider *p)
{
    for (int i = 0; i < PENDING_MAX; i++)
    {
        struct provider_req *req = p->pending[i];
        if (req == NULL || req->state != REQ_LOADING || req->block_id != p->msg.block_id)
            continue;

        // load
        struct cache_slot *slot = &(p->c->slots[req->slot]);
        memcpy(slot->data, p->msg.data, sizeof(slot->data));
        cache_mark_loaded(p->c, req->slot);
        memcpy(req->dst, slot->data + req->off, req->len);

        req->state = REQ_DONE;
        p->pending[i] = NULL;
        p->n_pending--;
        break;
    }
}

void on_read(void *ptr, ssize_t status)
{
    struct provider *p = ptr;
    ssize_t r = tcp_on_axread(&p->r, status);
    if (r == -EAGAIN)
        return;
    p->reading = 0;
    if (r <= 0)
    {
        fprintf(stderr, "read: %s\n", r == 0 ? "connection closed" : strerror((int)-r));
        for (int i = 0; i < PENDING_MAX; i++)
        {
            if (p->pending[i] != NULL)
            {
                p->pending[i]->state = REQ_ERROR;
                p->pending[i] = NULL;
            }
        }
        p->n_pending = 0;
        p->connected = 0;
        return;
    }

    complete_req(p);

    progress(p);
}

#include <assert.h>
#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <string.h>
#include <sys/socket.h>

#include "block.h"
#include "provider.h"
#include "cache.h"

#define PORT 8080

int provider_fake_init(struct provider *p, struct cache *c, const char *path)
{
    memset(p, 0, sizeof(*p));
    p->fd = -1;

    p->fd = open(path, O_RDONLY);
    if (p->fd < 0)
        return -1;

    p->c = c;

    return 0;
}

void provider_destroy(struct provider *p)
{
    if (p->fd >= 0)
    {
        close(p->fd);
        p->fd = -1;
    }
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

void provider_poll(struct provider *p)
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
            int slot_id = cache_load_req(p->c, req->block_id);
            {
                if (slot_id == -1)
                {
                    // 2. if cache miss happens, requests a new slot
                    req->state = REQ_WAIT_SLOT;
                }
                else
                {
                    // 3. if cache hits, resolves cache and mark requests as done
                    // get data
                    // todo: do we have to make it nonblock?
                    memcpy(req->dst, p->c->slots[slot_id].data + req->off, req->len);

                    req->state = REQ_DONE;
                }
            }
        }

        // 4. if slots are given, starts loading from remote
        // todo: local load for now
        if (req->state == REQ_WAIT_SLOT)
        {
            if (req->slot == -1)
            {
                req->slot = cache_reserve_slot(p->c, req->block_id);
                if (req->slot == -1)
                {
                    // slot not ready yet
                    continue;
                }
            }

            // load
            struct cache_slot *slot = &(p->c->slots[req->slot]);
            ssize_t r = pread(p->fd, slot->data, sizeof(slot->data), (off_t)req->block_id * SLOT_SIZE);
            if (r < 0 && errno == EWOULDBLOCK)
                continue;
            if (r < 0)
            {
                perror("read");
                cache_release_slot(p->c, req->slot);
                req->state = REQ_ERROR;
            }
            else
            {
                cache_mark_loaded(p->c, req->slot);
                memcpy(req->dst, slot->data + req->off, req->len);

                req->state = REQ_DONE;
            }
        }

        if (req->state == REQ_DONE || req->state == REQ_ERROR)
        {
            p->pending[i] = NULL;
            p->n_pending--;
        }
    }
}
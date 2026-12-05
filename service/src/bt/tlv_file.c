/*
 * tlv_file.c — btstack TLV store persisted to a file (link keys, last peer).
 * Small: entries live in RAM, every change rewrites the file.
 * File format: repeated { u32 tag, u32 len, len bytes } little endian.
 */
#include <string.h>
#include <stdlib.h>
#include "btstack_tlv.h"
#include "hb_sdk.h"
#include "nano_os.h"
#include "svc_fs.h"

typedef struct entry { struct entry *next; uint32_t tag, len; uint8_t data[]; } entry_t;
typedef struct { entry_t *head; const char *path; } tlv_ctx_t;

static tlv_ctx_t s_ctx;

static entry_t *find(tlv_ctx_t *c, uint32_t tag)
{
    for (entry_t *e = c->head; e; e = e->next) if (e->tag == tag) return e;
    return NULL;
}

static void save(tlv_ctx_t *c)
{
    uint32_t total = 0;
    for (entry_t *e = c->head; e; e = e->next) total += 8 + e->len;
    uint8_t *buf = malloc(total ? total : 1), *p = buf;
    if (!buf) return;
    for (entry_t *e = c->head; e; e = e->next) {
        memcpy(p, &e->tag, 4); memcpy(p + 4, &e->len, 4); memcpy(p + 8, e->data, e->len);
        p += 8 + e->len;
    }
    svc_fs_write(c->path, buf, total);
    free(buf);
}

static int get_tag(void *ctx, uint32_t tag, uint8_t *buf, uint32_t size)
{
    entry_t *e = find(ctx, tag);
    if (!e) return 0;
    if (buf) memcpy(buf, e->data, e->len < size ? e->len : size);
    return (int)e->len;
}

static void del(tlv_ctx_t *c, uint32_t tag)
{
    for (entry_t **pp = &c->head; *pp; pp = &(*pp)->next)
        if ((*pp)->tag == tag) { entry_t *e = *pp; *pp = e->next; free(e); return; }
}

static int store_tag(void *ctx, uint32_t tag, const uint8_t *data, uint32_t len)
{
    tlv_ctx_t *c = ctx;
    entry_t *old = find(c, tag);
    if (old && old->len == len && !memcmp(old->data, data, len)) return 0;
    del(c, tag);
    entry_t *e = malloc(sizeof *e + len);
    if (!e) return 1;
    e->tag = tag; e->len = len; memcpy(e->data, data, len);
    e->next = c->head; c->head = e;
    save(c);
    return 0;
}

static void delete_tag(void *ctx, uint32_t tag)
{
    tlv_ctx_t *c = ctx;
    if (!find(c, tag)) return;
    del(c, tag);
    save(c);
}

static const btstack_tlv_t s_impl = { get_tag, store_tag, delete_tag };

const btstack_tlv_t *tlv_file_init(const char *path, void **ctx_out)
{
    s_ctx.path = path;
    s_ctx.head = NULL;
    uint32_t n = 0;
    uint8_t *buf = svc_fs_read_all(path, &n);
    for (uint32_t off = 0; buf && off + 8 <= n;) {
        uint32_t tag, len;
        memcpy(&tag, buf + off, 4); memcpy(&len, buf + off + 4, 4);
        if (off + 8 + len > n) break;
        entry_t *e = malloc(sizeof *e + len);
        if (!e) break;
        e->tag = tag; e->len = len; memcpy(e->data, buf + off + 8, len);
        e->next = s_ctx.head; s_ctx.head = e;
        off += 8 + len;
    }
    free(buf);
    *ctx_out = &s_ctx;
    return &s_impl;
}

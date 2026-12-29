/* What the console's compiler made of the shaders, kept in a file beside the saves: it takes some 14 ms for each, which
 * is half a picture, and there are hundreds. So each is compiled once, the first time that the game needs it, and later
 * runs only read it. The GPU's thread finds and adds; a thread of its own writes.
 *
 * The file is a head, with the compiler's version, and then records. One that isn't whole, as when the console was
 * switched off meanwhile, ends what is read, and the file is written anew from what came before it. */
#include "gx.h"
#include "gpu_cache.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { SLOTS = 4096, MAGIC = 0x4D485331, HEAD = 128, MAX_RECORD = 1 << 20, MAX_FILE = 24 << 20 };
typedef struct Record { uint32_t magic, key[3], bytes, sum; } Record; /* then the bytes, up to a whole word */
typedef struct Known { struct Known *next; const Record *r; } Known;
static Known *known[SLOTS];
static char file[400], head[HEAD];
static int whole;                            /* whether the file is as this expects; else it is written from the start */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static const Record *waiting[SLOTS];         /* to be written; under the lock */
static uint32_t waiting_n, all_n;
static const Record *all[SLOTS];             /* under the lock too */
static int writing;

static uint32_t sum_of(const void *p, uint32_t bytes)
{
    const uint8_t *b = p;
    uint32_t h = 0x811C9DC5u ^ bytes;
    while (bytes--) h = (h ^ *b++) * 0x01000193u;
    return h;
}
static uint32_t record_sum(const Record *r) { return sum_of(r + 1, r->bytes) ^ sum_of(r->key, sizeof r->key); }
static uint32_t record_bytes(const Record *r) { return (uint32_t)sizeof *r + ((r->bytes + 3) & ~3u); }

static void key_of(const uint32_t *words, uint32_t n, uint32_t key[3])
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < n; i++) { h = (h ^ words[i]) * 0x100000001B3ull; h ^= h >> 29; }
    key[0] = (uint32_t)(h >> 32);
    key[1] = (uint32_t)h;
    key[2] = n;
}
static int learn(const Record *r)
{
    Known *k = malloc(sizeof *k);
    if (!k || all_n == SLOTS) { free(k); return 0; }
    k->r = r;
    k->next = known[r->key[1] % SLOTS];
    known[r->key[1] % SLOTS] = k;
    all[all_n++] = r;
    return 1;
}

uint32_t gpu_cache_open(const char *path, const char *version)
{
    snprintf(file, sizeof file, "%s", path);
    snprintf(head, sizeof head, "MHTRI360 shaders 1 %s", version);
    FILE *f = fopen(file, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    rewind(f);
    uint8_t *b = size >= HEAD && size <= MAX_FILE ? malloc((size_t)size) : NULL;
    int ok = b && fread(b, 1, (size_t)size, f) == (size_t)size && !memcmp(b, head, HEAD);
    fclose(f);
    if (!ok) { free(b); return 0; }
    uint32_t at = HEAD, end = (uint32_t)size;
    while (end - at >= sizeof(Record)) {     /* they stay where they were read */
        const Record *r = (const Record *)(const void *)(b + at);
        if (r->magic != MAGIC || r->bytes > MAX_RECORD || record_bytes(r) > end - at || r->sum != record_sum(r) || !learn(r)) break;
        at += record_bytes(r);
    }
    whole = at == end;
    return all_n;
}

const void *gpu_cache_find(const uint32_t *words, uint32_t n, uint32_t *bytes)
{
    uint32_t key[3];
    key_of(words, n, key);
    for (const Known *k = known[key[1] % SLOTS]; k; k = k->next)
        if (!memcmp(k->r->key, key, sizeof key)) { *bytes = k->r->bytes; return k->r + 1; }
    return NULL;
}

/* Only this thread touches the file once it is read */
static int write_records(void)
{
    static const Record *some[SLOTS];
    pthread_mutex_lock(&lock);
    uint32_t n = whole ? waiting_n : all_n;
    memcpy(some, whole ? waiting : all, n * sizeof *some);
    waiting_n = 0;
    pthread_mutex_unlock(&lock);
    if (!n) return 1;
    FILE *f = fopen(file, whole ? "ab" : "wb");
    if (!f) return 0;
    int ok = whole || fwrite(head, 1, HEAD, f) == HEAD;
    for (uint32_t i = 0; ok && i < n; i++) ok = fwrite(some[i], 1, record_bytes(some[i]), f) == record_bytes(some[i]);
    if (fclose(f)) ok = 0;
    whole = ok;                              /* else what is there may end anywhere: next time all of it */
    return ok;
}
static void *writer(void *arg)
{
    (void)arg;
#ifdef MHTRI360_XENON
    gpu_cache_thread();
#endif
    for (int failed = 0; failed < 3;) {
        struct timespec t = {2, 0};          /* they come many at a time */
        nanosleep(&t, NULL);
        if (!write_records()) failed++;
    }
    rt_log("[gpu] the shaders can't be kept in %s\n", file);
    return NULL;
}
int gpu_cache_flush(void) { return write_records(); }

void gpu_cache_add(const uint32_t *words, uint32_t n, const void *data, uint32_t bytes, int later)
{
    if (!file[0] || bytes > MAX_RECORD) return;
    Record *r = calloc(1, sizeof *r + bytes + 4);
    if (!r) return;
    r->magic = MAGIC;
    r->bytes = bytes;
    key_of(words, n, r->key);
    memcpy(r + 1, data, bytes);
    r->sum = record_sum(r);
    pthread_mutex_lock(&lock);
    int ok = learn(r);
    if (ok && waiting_n < SLOTS) waiting[waiting_n++] = r;
    pthread_mutex_unlock(&lock);
    if (!ok) { free(r); return; }
    if (later && !writing) {
        pthread_attr_t a;
        pthread_t id;
        writing = 1;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 256 * 1024);
        if (!pthread_create(&id, &a, writer, NULL)) pthread_detach(id);
    }
}

/* IOS, the Wii's I/O processor, as its clients see it: /dev/di (the disc), files of the NAND, /dev/es, /dev/stm.
 * Requests are served at once, but for the asynchronous reads and writes of files: those go to a thread, for the game to
 * mix its sound meanwhile. An asynchronous request's callback runs as an interrupt, as on the console. */
#include "rt_sys.h"
#include "funcs.h"
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef MHTRI360_XENON
#include <xsdk/thread.h>
#endif

enum { E_INVAL = -101, E_ACCESS = -102, E_EXIST = -105, E_NOENT = -106, IPC_ENOENT = -6, IPC_EINVAL = -4 };

/* ---- the disc: the partition's layout, put together from the extracted files ---- */
typedef struct { uint64_t off; uint32_t size; char *path; } Extent;
static Extent *extents;
static unsigned extent_count, extent_room;
static char root[256];
static uint8_t boot_bin[0x440], tmd[0x49E4];
static uint32_t tmd_size;

static void add_extent(uint64_t off, uint32_t size, const char *path)
{
    if (!size) return;
    if (extent_count == extent_room) {
        extent_room = extent_room ? extent_room * 2 : 1024;
        extents = realloc(extents, extent_room * sizeof *extents);
    }
    char *copy = malloc(strlen(path) + 1);
    if (!extents || !copy) { rt_log("[fault] no memory for the disc's file list\n"); rt_end(72); }
    extents[extent_count++] = (Extent){off, size, strcpy(copy, path)};
}
static int by_offset(const void *a, const void *b)
{
    uint64_t x = ((const Extent *)a)->off, y = ((const Extent *)b)->off;
    return (x > y) - (x < y);
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static uint8_t *load(const char *name, uint32_t *size)
{
    char path[600];
    snprintf(path, sizeof path, "%s/%s", root, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    uint8_t *p = n > 0 ? malloc((size_t)n) : NULL;
    if (p && fread(p, 1, (size_t)n, f) != (size_t)n) { free(p); p = NULL; }
    fclose(f);
    *size = (uint32_t)n;
    return p;
}

/* The file table: 12 bytes an entry, {type:8 name:24, offset / 4, size}; a folder's last word is the entry after it */
static int read_fst(const uint8_t *fst, uint32_t size)
{
    uint32_t n = size >= 12 ? be32(fst + 8) : 0, end[64];
    size_t len[64];
    char path[600] = "files";
    int depth = 0;
    if (!n || n > size / 12) return 0;
    end[0] = n;
    len[0] = strlen(path);
    for (uint32_t i = 1; i < n; i++) {
        while (depth && i >= end[depth]) depth--;
        const uint8_t *e = fst + 12 * i;
        uint32_t name = n * 12 + (be32(e) & 0xFFFFFF);
        if (name >= size || !memchr(fst + name, 0, size - name)) return 0;
        size_t used = len[depth] + (size_t)snprintf(path + len[depth], sizeof path - len[depth], "/%s", (const char *)fst + name);
        if (used >= sizeof path) return 0;
        if (e[0]) {
            if (++depth == 64) return 0;
            end[depth] = be32(e + 8);
            len[depth] = used;
        } else add_extent((uint64_t)be32(e + 4) << 2, be32(e + 8), path);
    }
    return 1;
}

int rt_option(const char *name) /* a file of that name beside the game, whatever is in it */
{
    char path[512];
    FILE *f = snprintf(path, sizeof path, "%s/%s.txt", root, name) < (int)sizeof path ? fopen(path, "rb") : NULL;
    if (f) fclose(f);
    return f != NULL;
}

int rt_disc_open(const char *dir)
{
    uint32_t size = 0, fst_size = 0;
    snprintf(root, sizeof root, "%s", dir);
    uint8_t *b = load("sys/boot.bin", &size), *fst = load("sys/fst.bin", &fst_size), *t;
    if (!b || size < sizeof boot_bin || !fst) {
        rt_log("[disc] sys/boot.bin or sys/fst.bin is missing in %s\n", dir);
        return 0;
    }
    memcpy(boot_bin, b, sizeof boot_bin);
    free(b);
    if ((t = load("tmd.bin", &tmd_size))) {
        if (tmd_size > sizeof tmd) tmd_size = sizeof tmd;
        memcpy(tmd, t, tmd_size);
        free(t);
    }
    add_extent(0, sizeof boot_bin, "sys/boot.bin");
    add_extent(0x440, 0x2000, "sys/bi2.bin");
    if ((b = load("sys/apploader.img", &size))) { add_extent(0x2440, size, "sys/apploader.img"); free(b); }
    add_extent((uint64_t)be32(boot_bin + 0x424) << 2, fst_size, "sys/fst.bin");
    if (!read_fst(fst, fst_size)) { rt_log("[disc] sys/fst.bin is damaged\n"); return 0; }
    free(fst);
    qsort(extents, extent_count, sizeof *extents, by_offset);
    rt_log("[disc] %.6s, %u files\n", (const char *)boot_bin, extent_count);
    return 1;
}

static void to_guest(uint32_t addr, const uint8_t *p, uint32_t n) { while (n--) rt_w8(addr++, *p++); }

static int guest_range(uint32_t addr, uint32_t size)
{
    uint32_t limit = addr & 0x10000000u ? 0x04000000u : 0x01800000u, off = addr & 0x03FFFFFFu;
    return rt_is_ram(addr) && off < limit && size <= limit - off;
}

void rt_disc_read(uint64_t off, uint32_t addr, uint32_t size)
{
    static FILE *file;
    static unsigned open_index = ~0u;
    memset(rt_ptr(addr), 0, size); /* gaps read as zeros */
    unsigned lo = 0, hi = extent_count;
    while (lo < hi) { /* the first extent that ends after off */
        unsigned mid = (lo + hi) / 2;
        if (extents[mid].off + extents[mid].size <= off) lo = mid + 1; else hi = mid;
    }
    for (; lo < extent_count && extents[lo].off < off + size; lo++) {
        const Extent *e = &extents[lo];
        uint64_t from = e->off > off ? e->off : off, to = e->off + e->size;
        if (to > off + size) to = off + size;
        if (to <= from) continue;
        if (open_index != lo) {
            char path[900];
            if (file) fclose(file);
            snprintf(path, sizeof path, "%s/%s", root, e->path);
            file = fopen(path, "rb");
            open_index = lo;
            if (!file) rt_log("[disc] can't open %s\n", path);
        }
        size_t want = (size_t)(to - from);
        if (!file || fseek(file, (long)(from - e->off), SEEK_SET) || fread(rt_ptr(addr) + (from - off), 1, want, file) != want)
            rt_log("[disc] short read of %s\n", e->path);
    }
}

static uint64_t title_id(void)
{
    return tmd_size >= 0x194 ? (uint64_t)be32(tmd + 0x18C) << 32 | be32(tmd + 0x190)
                             : 0x00010000ull << 32 | be32(boot_bin);
}

void rt_disc_boot_info(void)
{
    uint64_t fst_off = (uint64_t)be32(boot_bin + 0x424) << 2;
    uint32_t fst_size = be32(boot_bin + 0x428) << 2, fst_max = be32(boot_bin + 0x42C) << 2;
    if (fst_max < fst_size) fst_max = fst_size;
    uint32_t fst = (0x81800000u - fst_max) & ~31u, bi2 = fst - 0x2000;
    uint32_t ios = tmd_size >= 0x18C ? be32(tmd + 0x188) << 16 : 0x00380000u;
    rt_disc_read(fst_off, fst, fst_size);
    rt_disc_read(0x440, bi2, 0x2000);
    to_guest(0x80000000u, boot_bin, 32);
    static const uint32_t fixed[][2] = {
        {0x20, 0x0D15EA5E}, {0x24, 1}, {0x28, 0x01800000}, {0x2C, 0x23}, {0xEC, 0x81800000}, {0xF0, 0x01800000},
        {0xF8, 243000000}, {0xFC, 729000000},
        /* MEM1: size, simulated size, end, free from, free to (below); MEM2: the same */
        {0x3100, 0x01800000}, {0x3104, 0x01800000}, {0x3108, 0x81800000}, {0x3118, 0x04000000}, {0x311C, 0x04000000},
        {0x3120, 0x93400000}, {0x3124, 0x90000800}, {0x3128, 0x933E0000}, {0x3130, 0x933E0000}, {0x3134, 0x93400000},
        {0x3138, 0x11}, {0x3158, 0xFF16},
    };
    for (unsigned i = 0; i < sizeof fixed / sizeof *fixed; i++) rt_w32(0x80000000u + fixed[i][0], fixed[i][1]);
    rt_w32(0x80000034u, bi2);
    rt_w32(0x80000038u, fst);
    rt_w32(0x8000003Cu, fst_max);
    rt_w32(0x800000F4u, bi2);
    rt_w32(0x80003110u, bi2);
    rt_w32(0x80003140u, ios | 0xFFFF);
    rt_w32(0x80003188u, ios | 0xFFFF);
    to_guest(0x80003180u, boot_bin, 4);
    rt_w8(0x80003184u, 0x80); /* started from a disc */
}

/* ---- handles ---- */
enum { FREE, DI, ES, STM, FS, HID, NAND_FILE };
enum { HANDLES = 32 };
static struct { int kind, mode; FILE *f; } handles[HANDLES];

static int new_handle(int kind, FILE *f, int mode)
{
    for (int i = 0; i < HANDLES; i++)
        if (!handles[i].kind) { handles[i].kind = kind; handles[i].f = f; handles[i].mode = mode; return i; }
    if (f) fclose(f);
    return -8;
}
static int kind_of(int32_t fd) { return fd >= 0 && fd < HANDLES ? handles[fd].kind : FREE; }

/* ---- the NAND: a folder on the host ---- */
/* The host's path for a NAND path in guest memory; 0 when it isn't a plain absolute path */
static char nand[320]; /* the folder that stands for the console's NAND */
static int by_copy;    /* Xenia loses sight of a file that is moved to another folder, until it starts again */
static int nand_path(uint32_t p, char *out, size_t room)
{
    char s[65];
    int i = 0;
    while (i < 64 && (s[i] = (char)rt_r8(p + i))) i++;
    s[i] = 0;
    if (s[0] != '/' || strstr(s, "..") || strpbrk(s, "\\:")) return 0;
    if (i > 1 && s[i - 1] == '/') s[i - 1] = 0;
    return snprintf(out, room, "%s%s", nand, s) < (int)room;
}
static int is_dir(const char *p) { struct stat s; return !stat(p, &s) && S_ISDIR(s.st_mode); }
static int exists(const char *p) { struct stat s; return !stat(p, &s); }

static void make_dir(const char *p) { if (!exists(p)) mkdir(p, 0777); }

const char *rt_extras(void)
{
#ifdef MHTRI360_XENON
    static int made;
    if (!by_copy) return NULL;               /* a real console */
    if (!made++) make_dir("cache:/folhas");
    return "cache:/folhas";
#else
    return getenv("MHTRI360_SHOTS");
#endif
}

int rt_kept_file(const char *name, char *out, size_t room)
{
    const char *end = strrchr(nand, '/');
    return end && snprintf(out, room, "%.*s/%s", (int)(end - nand), nand, name) < (int)room;
}

static int copy_file(const char *from, const char *to)
{
    static uint8_t part[16384];
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    int ok = out != NULL;
    for (size_t n; ok && (n = fread(part, 1, sizeof part, in));) ok = fwrite(part, 1, n, out) == n;
    if (in) { ok = ok && !ferror(in); fclose(in); }
    if (out && fclose(out)) ok = 0;
    if (!ok && out) remove(to);
    return ok;
}
/* A save is written in /tmp and then moved to its own folder. The console renames a file only within its folder: a move
 * to another one is refused. So it is copied beside its new place, and takes it once it is whole. */
static int move_file(const char *from, const char *to)
{
    char beside[620];
    const char *a = strrchr(from, '/'), *b = strrchr(to, '/');
    if (is_dir(from)) return rename(from, to);
    if (!by_copy) {
        if (a - from == b - to && !strncmp(from, to, (size_t)(a - from)) && !rename(from, to)) return 0;
        snprintf(beside, sizeof beside, "%s.new", to);
        if (copy_file(from, beside)) {
            if (!rename(beside, to) || (exists(to) && !remove(to) && !rename(beside, to))) return remove(from), 0;
            remove(beside);
        }
    }
    if (exists(to)) remove(to);
    if (!copy_file(from, to)) return -1;
    remove(from);
    return 0;
}

static void clear_tmp(void) /* as the Wii does when it starts; a save that couldn't be finished may be there */
{
    char p[400], names[16][64];
    int n = 0;
    snprintf(p, sizeof p, "%s/tmp", nand);
    DIR *d = opendir(p);
    for (struct dirent *e; d && n < 16 && (e = readdir(d));)
        if (e->d_name[0] != '.' && strlen(e->d_name) < sizeof names[0]) strcpy(names[n++], e->d_name);
    if (d) closedir(d);
    while (n--) { snprintf(p, sizeof p, "%s/tmp/%s", nand, names[n]); if (!is_dir(p)) remove(p); }
}

static void make_nand(void)
{
    static const char *const dirs[] = {"", "/tmp", "/shared2", "/title"};
    char p[400];
    uint64_t t = title_id();
    for (unsigned i = 0; i < 4; i++) { snprintf(p, sizeof p, "%s%s", nand, dirs[i]); make_dir(p); }
    snprintf(p, sizeof p, "%s/title/%08x", nand, (unsigned)(t >> 32)); make_dir(p);
    snprintf(p, sizeof p, "%s/title/%08x/%08x", nand, (unsigned)(t >> 32), (unsigned)t); make_dir(p);
    snprintf(p, sizeof p, "%s/title/%08x/%08x/data", nand, (unsigned)(t >> 32), (unsigned)t); make_dir(p);
    clear_tmp();
}
void rt_nand_init(void)
{
#ifndef MHTRI360_XENON
    snprintf(nand, sizeof nand, "%s/nand_teste", root); /* a test's saves aren't the player's */
    make_nand();
#else
    /* The folder being there says nothing: it may have come with the game's files, where nothing can be written */
    char p[400];
    snprintf(nand, sizeof nand, "%s/nand", root);
    make_nand();
    snprintf(p, sizeof p, "%s/tmp/test", nand);
    FILE *f = fopen(p, "wb");
    if (f) { fclose(f); remove(p); rt_log("[ios] saves go to the folder nand, beside the .xex\n"); return; }
    rt_log("[ios] can't write beside the .xex, as in Xenia: saves go to cache:\\nand\n");
    snprintf(nand, sizeof nand, "cache:/nand");
    by_copy = 1;
    make_nand();
#endif
}

static int32_t fs_ioctl(uint32_t cmd, uint32_t in, uint32_t out)
{
    char a[600], b[600];
    switch (cmd) {
    case 2: /* statistics: 16 KB clusters free, used... */
        for (int i = 0; i < 7; i++) rt_w32(out + 4 * i, 0);
        rt_w32(out, 0x4000); rt_w32(out + 4, 0x7000); rt_w32(out + 16, 0x1000);
        return 0;
    case 3: case 9: { /* new folder, new file: {uid, gid:16, path...} */
        if (!nand_path(in + 6, a, sizeof a)) return E_INVAL;
        if (exists(a)) return E_EXIST;
        if (cmd == 3) {
            if (!mkdir(a, 0777)) return 0;
            rt_log("[ios] can't make the folder %s: error %d\n", a, errno);
            return E_NOENT;
        }
        FILE *f = fopen(a, "wb");
        if (!f) { rt_log("[ios] can't make the file %s: error %d\n", a, errno); return E_NOENT; }
        fclose(f);
        return 0;
    }
    case 5: return nand_path(in + 6, a, sizeof a) && exists(a) ? 0 : E_NOENT; /* owners aren't kept */
    case 6:
        if (!nand_path(in, a, sizeof a) || !exists(a)) return E_NOENT;
        rt_w32(out, 0x1000);
        rt_w16(out + 4, 0x3031);
        for (uint32_t i = 0; i < 64; i++) rt_w8(out + 6 + i, rt_r8(in + i));
        rt_w8(out + 70, 3); rt_w8(out + 71, 3); rt_w8(out + 72, 3); rt_w8(out + 73, 0);
        return 0;
    case 7: return !nand_path(in, a, sizeof a) ? E_INVAL : remove(a) ? E_NOENT : 0;
    case 8:
        if (!nand_path(in, a, sizeof a) || !nand_path(in + 64, b, sizeof b)) return E_INVAL;
        if (!exists(a)) return E_NOENT;
        if (move_file(a, b)) { rt_log("[ios] can't move %s to %s: error %d\n", a, b, errno); return E_ACCESS; }
        rt_log("[ios] saved %s\n", b);
        return 0;
    default: rt_log("[ios] /dev/fs: ioctl %u isn't implemented\n", cmd); return E_INVAL;
    }
}

static void usage(const char *path, uint32_t *blocks, uint32_t *nodes)
{
    struct stat s;
    if (stat(path, &s)) return;
    ++*nodes;
    if (!S_ISDIR(s.st_mode)) { *blocks += (uint32_t)((s.st_size + 0x3FFF) / 0x4000); return; }
    DIR *d = opendir(path);
    for (struct dirent *e; d && (e = readdir(d));) {
        char p[900];
        if (e->d_name[0] != '.' && snprintf(p, sizeof p, "%s/%s", path, e->d_name) < (int)sizeof p) usage(p, blocks, nodes);
    }
    if (d) closedir(d);
}

#define VEC(i) rt_r32(vec + 8 * (i))

static int32_t fs_ioctlv(uint32_t cmd, uint32_t in, uint32_t out, uint32_t vec)
{
    char a[600];
    if (!in || !out || !nand_path(VEC(0), a, sizeof a)) return E_INVAL;
    if (!exists(a)) return E_NOENT;
    if (cmd == 12 && out >= 2) {
        uint32_t blocks = 0, nodes = 0;
        usage(a, &blocks, &nodes);
        rt_w32(VEC(in), blocks);
        rt_w32(VEC(in + 1), nodes);
        return 0;
    }
    if (cmd == 4) {
        uint32_t max = in > 1 ? rt_r32(VEC(1)) : ~0u, list = out > 1 ? VEC(in) : 0, n = 0;
        DIR *d = is_dir(a) ? opendir(a) : NULL;
        if (!d) return E_INVAL;
        for (struct dirent *e; n < max && (e = readdir(d));) {
            size_t len = strlen(e->d_name);
            if (e->d_name[0] == '.' || len > 12) continue;
            if (list) { to_guest(list, (const uint8_t *)e->d_name, (uint32_t)len + 1); list += (uint32_t)len + 1; }
            n++;
        }
        closedir(d);
        rt_w32(VEC(in + out - 1), n);
        return 0;
    }
    rt_log("[ios] /dev/fs: ioctlv %u isn't implemented\n", cmd);
    return E_INVAL;
}

/* ---- /dev/di: 1 is success, 2 an error of the drive, whose code the next E0 command gives ---- */
#define DISC_SIZE 0x118280000ull /* one layer */
static uint32_t drive_error;
static int32_t drive_fails(uint32_t code) { drive_error = code; return 2; }

static int32_t di_ioctl(uint32_t cmd, uint32_t in, uint32_t out, uint32_t out_size)
{
    uint32_t size = rt_r32(in + 4);
    uint64_t off = (uint64_t)rt_r32(in + 8) << 2;
    switch (cmd) {
    case 0x12: /* the drive's identity */
        for (uint32_t i = 0; i + 4 <= out_size; i += 4) rt_w32(out + i, i == 4 ? 0x20080714u : i ? 0 : 2);
        return 1;
    case 0x70: to_guest(out, boot_bin, 32); return 1;
    case 0x71:
        if (size > out_size || !guest_range(out, size)) return 2;
        rt_disc_read(off, out, size);
        return 1;
    case 0x8D: { /* outside the partition: the disc's header and a table with one partition */
        if (off + size > DISC_SIZE) return drive_fails(0x052100); /* no such block: the SDK checks for this at start-up */
        if (size > out_size || !guest_range(out, size)) return 2;
        memset(rt_ptr(out), 0, size);
        for (uint32_t i = 0; i + 4 <= size; i += 4) {
            uint64_t at = off + i;
            if (at < 0x60) rt_w32(out + i, be32(boot_bin + at));
            else if (at == 0x40000) rt_w32(out + i, 1);
            else if (at == 0x40004) rt_w32(out + i, 0x40020 >> 2);
            else if (at == 0x40020) rt_w32(out + i, 0xF800000 >> 2);
        }
        return 1;
    }
    case 0x88: if (out_size >= 4) rt_w32(out, 2); return 1;       /* a disc is in */
    case 0x7A: if (out_size >= 4) rt_w32(out, 0); return 1;       /* cover register: closed */
    case 0x95: case 0x96: if (out_size >= 4) rt_w32(out, 0); return 1;
    case 0xE0: if (out_size >= 4) rt_w32(out, drive_error); drive_error = 0; return 1;
    case 0xA4: return drive_fails(0x052000); /* DVD-Video's keys: a command that this drive doesn't have */
    case 0x79: case 0x7E: case 0x8C: case 0x86: case 0x87: case 0x89: case 0x8A: case 0x8E: case 0xAB: case 0xDD: case 0xE3: case 0xE4: return 1;
    default: rt_log("[ios] /dev/di: command %02X isn't implemented\n", cmd); return 2;
    }
}

static int32_t es_ioctlv(uint32_t cmd, uint32_t in, uint32_t out, uint32_t vec)
{
    uint64_t t = title_id();
    if (cmd == 0x20 && out) { rt_w64(VEC(in), t); return 0; }
    if (cmd == 0x1D && in && out) {
        char p[40];
        uint64_t id = rt_r64(VEC(0));
        int n = snprintf(p, sizeof p, "/title/%08x/%08x/data", (unsigned)(id >> 32), (unsigned)id);
        to_guest(VEC(in), (const uint8_t *)p, (uint32_t)n + 1);
        return 0;
    }
    rt_log("[ios] /dev/es: ioctlv %02X isn't implemented\n", cmd);
    return -1017;
}

/* ---- the calls ---- */
static int32_t do_open(uint32_t path, uint32_t mode)
{
    static const struct { const char *name; int kind; } devices[] = {
        {"/dev/di", DI}, {"/dev/es", ES}, {"/dev/fs", FS}, {"/dev/stm/immediate", STM}, {"/dev/stm/eventhook", STM}, {"/dev/usb/hid", HID}};
    char s[65], host[600];
    int i = 0;
    while (i < 64 && (s[i] = (char)rt_r8(path + i))) i++;
    s[i] = 0;
    for (unsigned k = 0; k < sizeof devices / sizeof *devices; k++)
        if (!strcmp(s, devices[k].name)) return new_handle(devices[k].kind, NULL, 0);
    if (!strncmp(s, "/dev/", 5) || !nand_path(path, host, sizeof host)) {
        rt_log("[ios] no device %s\n", s);
        return IPC_ENOENT;
    }
    FILE *f = exists(host) && !is_dir(host) ? fopen(host, mode & 2 ? "r+b" : "rb") : NULL;
    if (!f) { rt_log("[ios] no file %s\n", s); return E_NOENT; }
    return new_handle(NAND_FILE, f, (int)mode);
}
static int32_t do_close(int32_t fd)
{
    if (!kind_of(fd)) return IPC_EINVAL;
    if (handles[fd].f) fclose(handles[fd].f);
    handles[fd].kind = FREE;
    handles[fd].f = NULL;
    return 0;
}
static int32_t do_transfer(int32_t fd, uint32_t addr, uint32_t size, int write)
{
    if (kind_of(fd) != NAND_FILE) return IPC_EINVAL;
    if (!size) return 0;
    if (!guest_range(addr, size)) return E_INVAL;
    if (!(handles[fd].mode & (write ? 2 : 1))) return E_ACCESS;
    fseek(handles[fd].f, 0, SEEK_CUR); /* C wants it between a read and a write */
    size_t n = write ? fwrite(rt_ptr(addr), 1, size, handles[fd].f) : fread(rt_ptr(addr), 1, size, handles[fd].f);
    if (write && (fflush(handles[fd].f) || n < size)) rt_log("[ios] a write of %u bytes stopped after %u: error %d\n", size, (unsigned)n, errno);
    return (int32_t)n;
}
static int32_t do_seek(int32_t fd, int32_t off, uint32_t whence)
{
    if (kind_of(fd) != NAND_FILE || whence > 2) return E_INVAL;
    static const int from[] = {SEEK_SET, SEEK_CUR, SEEK_END};
    return fseek(handles[fd].f, off, from[whence]) ? E_INVAL : (int32_t)ftell(handles[fd].f);
}
static int32_t do_ioctl(int32_t fd, uint32_t cmd, uint32_t in, uint32_t out, uint32_t out_size, int *later)
{
    switch (kind_of(fd)) {
    case DI: return di_ioctl(cmd, in, out, out_size);
    case FS: return fs_ioctl(cmd, in, out);
    case STM: *later = cmd == 0x1000; return 0; /* the hook answers when a button of the console is pressed */
    case HID: /* USB keyboards: none. The game's own on the screen wants the library to start, all the same */
        if (cmd == 0) { *later = 1; return 0; } /* answers when something is plugged in */
        if (cmd == 6) return 0x40001;           /* the version */
        if (cmd == 7) return 0;
        break;
    case NAND_FILE:
        if (cmd == 11) {
            FILE *f = handles[fd].f;
            long at = ftell(f);
            fseek(f, 0, SEEK_END);
            rt_w32(out, (uint32_t)ftell(f));
            rt_w32(out + 4, (uint32_t)at);
            fseek(f, at, SEEK_SET);
            return 0;
        }
        break;
    }
    rt_log("[ios] ioctl %u on handle %d isn't implemented\n", cmd, (int)fd);
    return IPC_EINVAL;
}
static int32_t do_ioctlv(int32_t fd, uint32_t cmd, uint32_t in, uint32_t out, uint32_t vec)
{
    switch (kind_of(fd)) {
    case DI:
        if (cmd >= 0x90 && cmd <= 0x94) return 1; /* other ways to open it, for a disc put in later */
        if (cmd != 0x8B) break;
        /* opens the partition: gives its TMD and an error block */
        if (out && tmd_size && VEC(in)) to_guest(VEC(in), tmd, tmd_size < rt_r32(vec + 8 * in + 4) ? tmd_size : rt_r32(vec + 8 * in + 4));
        return 1;
    case FS: return fs_ioctlv(cmd, in, out, vec);
    case ES: return es_ioctlv(cmd, in, out, vec);
    }
    rt_log("[ios] ioctlv %u on handle %d isn't implemented\n", cmd, (int)fd);
    return IPC_EINVAL;
}

/* ---- the thread for files ----
 * Its jobs are done in order. The game's thread adds them and, at a poll, hands the results to their callbacks. */
enum { JOBS = 16, READ_DISC, READ_FILE, WRITE_FILE };
static struct { uint64_t off; int kind; int32_t fd, result; uint32_t addr, size, fn, arg; } jobs[JOBS];
static uint32_t jobs_in, jobs_done, jobs_told, file_jobs; /* file_jobs: the last one on a file of the NAND, plus 1 */
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jobs_wake = PTHREAD_COND_INITIALIZER;
#define LOAD(v) __atomic_load_n(&(v), __ATOMIC_ACQUIRE)

static void do_job(uint32_t i)
{
    i %= JOBS;
    if (jobs[i].kind == READ_DISC) { rt_disc_read(jobs[i].off, jobs[i].addr, jobs[i].size); jobs[i].result = 1; }
    else jobs[i].result = do_transfer(jobs[i].fd, jobs[i].addr, jobs[i].size, jobs[i].kind == WRITE_FILE);
}
static void *files(void *arg)
{
    (void)arg;
#ifdef MHTRI360_XENON
    (void)xsdk_thread_move(5);
#endif
    for (uint32_t i = 0;; i++) {
        pthread_mutex_lock(&jobs_lock);
        while (jobs_in == i) pthread_cond_wait(&jobs_wake, &jobs_lock);
        pthread_mutex_unlock(&jobs_lock);
        do_job(i);
        __atomic_store_n(&jobs_done, i + 1, __ATOMIC_RELEASE);
    }
    return NULL;
}
static void wait_for_jobs(uint32_t upto) { for (uint32_t since = 0; (int32_t)(LOAD(jobs_done) - upto) < 0;) rt_rest(&since); }
static void files_settled(void) { wait_for_jobs(file_jobs); } /* before anything else is done with the NAND */

int rt_ios_busy(void) { return jobs_told != jobs_in; }
int rt_files_busy(void) { return LOAD(jobs_done) != LOAD(jobs_in); }
void rt_ios_tick(void)
{
    for (; jobs_told != LOAD(jobs_done); jobs_told++)
        rt_call_back(jobs[jobs_told % JOBS].fn, (uint32_t)jobs[jobs_told % JOBS].result, jobs[jobs_told % JOBS].arg);
}
static void add_job(int kind, uint64_t off, int32_t fd, uint32_t addr, uint32_t size, uint32_t fn, uint32_t arg)
{
    static int started;
    if (!started) {
        pthread_attr_t a;
        pthread_t id;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 256 * 1024);
        started = pthread_create(&id, &a, files, NULL) ? -1 : 1;
        if (started > 0) pthread_detach(id);
    }
    if (jobs_in - jobs_told == JOBS) { wait_for_jobs(jobs_told + 1); rt_ios_tick(); }
    uint32_t i = jobs_in % JOBS;
    jobs[i].kind = kind; jobs[i].off = off; jobs[i].fd = fd; jobs[i].addr = addr; jobs[i].size = size; jobs[i].fn = fn; jobs[i].arg = arg;
    if (kind != READ_DISC) file_jobs = jobs_in + 1;
    if (started < 0) { do_job(jobs_in); jobs_in++; jobs_done = jobs_in; return; }
    pthread_mutex_lock(&jobs_lock);
    jobs_in++;
    pthread_cond_signal(&jobs_wake);
    pthread_mutex_unlock(&jobs_lock);
}

#define R(n) c->r[n]
/* Runs a request; the asynchronous form answers 0 now and gives the result to its callback */
#define SYNC(name, expr) void hle_##name(Ctx *c) { files_settled(); R(3) = (uint32_t)(expr); }
#define ASYNC(name, cb, expr) void hle_##name(Ctx *c) { files_settled(); int32_t v = (expr); rt_call_back(R(cb), (uint32_t)v, R((cb) + 1)); R(3) = 0; }
#define FD (int32_t)R(3)
SYNC(IOS_Open, do_open(R(3), R(4)))
SYNC(IOS_OpenTimed, do_open(R(3), R(4)))
ASYNC(IOS_OpenAsync, 5, do_open(R(3), R(4)))
SYNC(IOS_Close, do_close(FD))
SYNC(IOS_CloseTimed, do_close(FD))
ASYNC(IOS_CloseAsync, 4, do_close(FD))
SYNC(IOS_Read, do_transfer(FD, R(4), R(5), 0))
void hle_IOS_ReadAsync(Ctx *c) { add_job(READ_FILE, 0, FD, R(4), R(5), R(6), R(7)); R(3) = 0; }
SYNC(IOS_Write, do_transfer(FD, R(4), R(5), 1))
void hle_IOS_WriteAsync(Ctx *c) { add_job(WRITE_FILE, 0, FD, R(4), R(5), R(6), R(7)); R(3) = 0; }
ASYNC(IOS_SeekAsync, 6, do_seek(FD, (int32_t)R(4), R(5)))
SYNC(IOS_Ioctlv, do_ioctlv(FD, R(4), R(5), R(6), R(7)))
ASYNC(IOS_IoctlvAsync, 8, do_ioctlv(FD, R(4), R(5), R(6), R(7)))
void hle_IOS_Ioctl(Ctx *c)
{
    int later = 0;
    if (kind_of(FD) == DI) wait_for_jobs(jobs_in); else files_settled();
    R(3) = (uint32_t)do_ioctl(FD, R(4), R(5), R(7), R(8), &later);
}
void hle_IOS_IoctlAsync(Ctx *c)
{
    int later = 0;
    if (kind_of(FD) == DI && R(4) == 0x71) { /* a read of the disc */
        uint32_t size = rt_r32(R(5) + 4);
        if (size <= R(8) && guest_range(R(7), size)) {
            add_job(READ_DISC, (uint64_t)rt_r32(R(5) + 8) << 2, 0, R(7), size, R(9), R(10));
            R(3) = 0;
            return;
        }
    }
    if (kind_of(FD) != DI) files_settled();
    int32_t v = do_ioctl(FD, R(4), R(5), R(7), R(8), &later);
    if (!later) rt_call_back(R(9), (uint32_t)v, R(10));
    R(3) = 0;
}
void hle_IOS_IoctlvReboot(Ctx *c) { rt_fault(c, "the game asked to start another title", R(4)); rt_end(0); }

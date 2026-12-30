/* Achievements on the player's Xbox profile, for whoever wants them.
 *
 * The game keeps in its save what the player has done, so nothing is counted here: every so often the save is asked, with
 * the game's own functions, and whatever it shows for the first time is handed to the console. A save from before there
 * were achievements gets the ones it has earned as soon as it is in the village.
 *
 * The console is only told once the player has said so. A title that isn't a real one leaves its name in the profile, and
 * that may get a console banned from Xbox Live; so at the game's start the profile that is signed in is asked, once, and
 * its answer kept in conquistas.txt. Nothing is written to a profile that hasn't said yes.
 *
 * The list is conquistas/lista.txt, which tools/conquistas.py makes conquistas.h and the .xex's database of. */
#include "rt_sys.h"
#include "rt_memory.h"
#include <stdio.h>

enum { STORY, QUEST, STARS, AWARD, CROWN, PIG, CODEX, SKILLS, LIST };
static const struct { uint8_t kind; uint16_t value; const char *text, *name; } rules[] = {
#define RULE(kind, value, text, name) {kind, value, text, name},
#include "conquistas.h"
#undef RULE
};
enum { RULES = sizeof rules / sizeof *rules };
_Static_assert(RULES <= 64, "one bit each");
static uint64_t won;                         /* what the save has shown: a bit each; the game's thread's */
static uint32_t told[2];                     /* the same in halves, for the watch's */

/* ---- what the save shows ----
 * Addresses of the American version, as all of the decomp's */
enum { SAVE = 0x80794880, QUESTS = 0x80794C3C, QUEST_COUNT = 0x80794C44 }; /* pointers, and a count */
enum { SIZES = 0x3BC0, COMPANION_SKILLS = 0x519C };                        /* in the save */
enum { SKILL_FLAGS = 0x805E718C, SKILL_ITEMS = 0x805E71D8 };
enum { MONSTERS = 41, LIST_ROWS = 35, ITEMS = 747, VILLAGE = 64, NO_MONSTER = 255 };

void guest_userdata_progress_flag_ck(Ctx *c);
void guest_userdata_flag_ck(Ctx *c);
void guest_userdata_box_item_ck(Ctx *c);
void guest_userdata_award_bit_ck(Ctx *c);
void guest_lb_unlock_cond_ck(Ctx *c);
void guest_monster_size_crown_get(Ctx *c);
void guest_monster_mark_ck(Ctx *c);
void guest_menu_row_table_get(Ctx *c);
void guest_str_tbl_33_get(Ctx *c);
void guest_ItemName__FUs(Ctx *c);
void guest_ai_npc_level_get(Ctx *c);
void guest_ai_skill_mask_get(Ctx *c);
static uint32_t ask(Ctx *c, void (*fn)(Ctx *), uint32_t a, uint32_t b) { c->r[3] = a; c->r[4] = b; fn(c); return c->r[3]; }
#define ASK(fn, a, b) ask(c, guest_##fn, a, b)

static int letter(int ch) { return ch >= 'A' && ch <= 'Z' ? ch + 32 : (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ? ch : 0; }
/* Whether the game's text at p is this one, or has it somewhere: by letters and figures alone, however it writes the rest */
static int says(uint32_t p, const char *text, int somewhere)
{
    char has[96];
    int n = 0, k = 0;
    char wants[64];
    if (!p || !rt_is_ram(p) || !rt_is_ram(p + 200)) return 0;
    for (uint32_t i = 0; i < 200 && n < (int)sizeof has - 1; i++) {
        int ch = rt_r8(p + i);
        if (!ch) break;
        if ((ch = letter(ch))) has[n++] = (char)ch;
    }
    has[n] = 0;
    for (; *text && k < (int)sizeof wants - 1; text++) if (letter(*text)) wants[k++] = (char)letter(*text);
    wants[k] = 0;
    return k && (somewhere ? strstr(has, wants) != NULL : !strcmp(has, wants));
}

/* The village's quests, by the game's own list: it is read when the game has just loaded it. The titles tell which number
 * is whose, and a quest's category which stars it has. */
static struct { uint16_t id; uint8_t stars; } village[VILLAGE];
static uint32_t village_count;
static uint16_t quest_ids[RULES];
void achieve_quests(void)
{
    uint32_t list = rt_r32(QUESTS), count = rt_r32(QUEST_COUNT), n = 0, first = 256, strange = 0;
    if (!list || !rt_is_ram(list) || count - 1 >= 256) return;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t p = rt_r32(list + 4 * i);
        if (!p || !rt_is_ram(p)) return;
        uint32_t id = rt_r16(p + 0x2C);
        if (id < 1000 || id >= 3000 || n == VILLAGE) continue; /* the city's, and events */
        village[n].id = (uint16_t)id;
        village[n].stars = rt_r8(p + 0x8A);
        if (id == 1000) first = village[n].stars; /* one star */
        n++;
        for (uint32_t k = 0; k < RULES; k++) if (rules[k].kind == QUEST && says(p, rules[k].text, 0)) quest_ids[k] = (uint16_t)id;
    }
    if (!n || first > 255) return;           /* the arena's, or the city's */
    if (!village_count) {
        for (uint32_t k = 0; k < RULES; k++) if (rules[k].kind == QUEST && quest_ids[k] != rules[k].value) {
            rt_log("[awards] \"%s\" is quest %u, not %u\n", rules[k].text, quest_ids[k], rules[k].value);
            strange++;
        }
        rt_log("[awards] %u village quests, one star is category %u; %u titles not as expected\n", n, first, strange);
    }
    for (uint32_t i = 0; i < n; i++) village[i].stars = (uint8_t)(village[i].stars - first + 1);
    village_count = n;
}
static int stars(Ctx *c, uint32_t wanted)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < village_count; i++) {
        if (village[i].stars != wanted) continue;
        if (!ASK(userdata_flag_ck, village[i].id, 0)) return 0;
        n++;
    }
    return n > 0;
}

static uint8_t monster_of[RULES];            /* a crown's */
static uint16_t codices[32];
static uint32_t codex_count;
static uint8_t row_of[LIST_ROWS], row_large[LIST_ROWS]; /* the Monster List: 0 and 1 its small and large ones, 2 those that no village shows */
static int listed;
static void learn(Ctx *c) /* by the game's own names; in the village, where all of them are loaded */
{
    static int known;
    if (known) return;
    uint32_t names = 0, rows = ASK(menu_row_table_get, 0, 0);
    for (uint32_t k = 0; k < RULES; k++) {
        if (rules[k].kind != CROWN) continue;
        monster_of[k] = NO_MONSTER;
        for (uint32_t m = 0; m < MONSTERS && monster_of[k] == NO_MONSTER; m++)
            if (says(ASK(str_tbl_33_get, m, 0), rules[k].text, 0)) { monster_of[k] = (uint8_t)m; names++; }
    }
    codex_count = 0;
    for (uint32_t i = 1; i < ITEMS && codex_count < 32; i++) if (says(ASK(ItemName__FUs, i, 0), "codex", 1)) codices[codex_count++] = (uint16_t)i;
    listed = rows && rt_is_ram(rows);
    uint32_t of[3] = {0, 0, 0};
    for (uint32_t i = 0; listed && i < LIST_ROWS; i++) {
        uint32_t name = ASK(str_tbl_33_get, row_of[i] = rt_r8(rows + 4 * i), 0);
        /* kind 1 of a row has sizes and captures, which small monsters don't; nor do the largest three, two of them the city's */
        row_large[i] = says(name, "Jhen Mohran", 0) || says(name, "Alatreon", 0) ? 2 : rt_r8(rows + 4 * i + 1) == 1 || says(name, "Ceadeus", 0);
        of[row_large[i]]++;
    }
    known = names && codex_count && listed;
    rt_log("[awards] %u monsters with a crown, %u codices, a list of %u small and %u large monsters\n", names, codex_count, of[0], of[1]);
}

static int skills(Ctx *c, uint32_t save) /* those that come with its levels, those of the hunts and those of the village */
{
    uint32_t all = ASK(ai_skill_mask_get, ASK(ai_npc_level_get, 0xFFFF, 0) & 255, 0);
    for (uint32_t p = SKILL_FLAGS; rt_r16(p) != 0xFFFF && p < SKILL_FLAGS + 0x4C; p += 4) all |= 1u << (rt_r16(p + 2) & 31);
    for (uint32_t p = SKILL_ITEMS; rt_r16(p) != 0xFFFF && p < SKILL_ITEMS + 0x24; p += 6) all |= 1u << (rt_r16(p + 4) & 31);
    return !(all & ~rt_r32(save + COMPANION_SKILLS));
}

static int shows(Ctx *c, uint32_t k, uint32_t save, int in_village)
{
    uint32_t n = 0, v = rules[k].value;
    switch (rules[k].kind) {
    case STORY: return (ASK(lb_unlock_cond_ck, v, 0) & 255) != 0;
    case QUEST: return ASK(userdata_flag_ck, quest_ids[k] ? quest_ids[k] : v, 0) != 0;
    case STARS: return stars(c, v);
    case AWARD: return ASK(userdata_award_bit_ck, save, v) != 0;
    case PIG:                                /* the outfits that aren't there from the start */
        for (uint32_t f = 0x46; f <= 0x4A; f++) n += ASK(userdata_progress_flag_ck, f, 0) != 0;
        return n == 5;
    case SKILLS: return skills(c, save);
    case CROWN: {                            /* the monsters' sizes are only sure to be loaded there */
        if (!in_village || monster_of[k] == NO_MONSTER) return 0;
        uint32_t crown = ASK(monster_size_crown_get, monster_of[k], rt_r16(save + SIZES + 4 * monster_of[k] + 2)) & 255;
        return crown == 1 || crown == 2;     /* gold, silver */
    }
    case CODEX:
        while (n < codex_count && ASK(userdata_box_item_ck, save, codices[n])) n++;
        return codex_count && n == codex_count;
    case LIST:
        for (uint32_t i = 0; i < LIST_ROWS; i++) {
            if (!listed) return 0;
            if (row_large[i] == v && !ASK(monster_mark_ck, row_of[i], 0)) return 0;
        }
        return 1;
    }
    return 0;
}

static void look(Ctx *c, int in_village)
{
    uint32_t save = rt_r32(SAVE);
    if (!save || !rt_is_ram(save)) return;
    Ctx kept = *c;
    if (in_village) learn(c);
    for (uint32_t k = 0; k < RULES; k++) {
        if (won >> k & 1 || !shows(c, k, save, in_village)) continue;
        rt_log("[awards] %u, \"%s\"\n", k + 1, rules[k].name);
        won |= 1ull << k;
        __atomic_store_n(&told[k / 32], (uint32_t)(won >> k / 32 * 32), __ATOMIC_RELEASE);
    }
    *c = kept;
}

/* The game checks its own awards each time the village comes up: then the save is there, and all else that is asked for.
 * After that some of it can happen at any time, by a talk or a trade. */
void orig_lb_award_check_all(Ctx *c);
void orig_quest_init__FUc(Ctx *c);
static int seen_village;
void hle_lb_award_check_all(Ctx *c)
{
    orig_lb_award_check_all(c);
    look(c, 1);
    seen_village = 1;
}
void hle_quest_init__FUc(Ctx *c)
{
    uint32_t kind = c->r[3] & 255;
    orig_quest_init__FUc(c);
    if (!kind) achieve_quests();
}
void achieve_frame(Ctx *c)
{
    static uint32_t pictures;
    if (seen_village && ++pictures % 64 == 0) look(c, 0);
}

/* ---- the console's part, on the watch's thread ---- */
#ifdef MHTRI360_XENON
#include <xsdk/kernel.h>
#include <xsdk/system.h>
#include <xsdk/xam.h>

/* The names and pictures, in the .xex's own data: tools/xex.py tells the console where */
__asm__(".section .rodata.conquistas,\"a\"\n.balign 16\n.globl achieve_database\nachieve_database:\n.incbin \"" ACHIEVE_DATABASE "\"\n.balign 4\n.previous");
extern const uint8_t achieve_database[];

/* One of xam.xex that xsdk hasn't: XMsgStartIORequest, 0x1F7, in the form its tools/gen_imports.py gives the others */
__asm__(".section .rodata.xsdk_imp_XMsgStartIORequest,\"a\"\n.balign 4\nxsdk_imp_XMsgStartIORequest:\n.long 0x1F7\n"
        ".section .text.xsdk_thunk_XMsgStartIORequest,\"ax\"\n.balign 16\n.globl XMsgStartIORequest\n.type XMsgStartIORequest,@function\n"
        "XMsgStartIORequest:\n.long 0x010001F7\n.long 0x020001F7\nmtctr 11\nbctr\n.size XMsgStartIORequest,.-XMsgStartIORequest\n"
        ".section .xsdk.imports,\"\"\n.long xsdk_imp_XMsgStartIORequest\n.long XMsgStartIORequest\n.long 0x1F7\n.long 0\n"
        ".ascii \"xam.xex\\0\\0\\0\\0\\0\\0\\0\\0\\0\"\n.previous");
uint32_t XMsgStartIORequest(uint32_t app, uint32_t message, XAM_OVERLAPPED *overlapped, void *buffer, uint32_t bytes);
enum { XGI = 0xFB, WRITE_ACHIEVEMENTS = 0xB0008 };

enum { PATIENCE = 60000, NO_PICTURE = 10000, CLOSED = 5000, TRIES = 5 }; /* the first three in ms */
enum { START, ASKING, DECIDED };
static volatile int stage;                   /* START to DECIDED: the game waits to begin until then */

static uint32_t profile(uint64_t *xuid) /* the one that is signed in */
{
    for (uint32_t user = 0; user < XSDK_XAM_USERS; user++)
        if (XamUserGetSigninState(user) && (!XamUserGetXUID(user, 1, xuid) || !XamUserGetXUID(user, 7, xuid)) && *xuid) return user;
    *xuid = 0;
    return XSDK_XAM_USER_NONE;
}
/* conquistas.txt: a line for each profile, its number and sim or nao. To be asked again, delete it. */
static int answer(uint64_t xuid) /* 1 yes, 0 no, -1 never asked */
{
    char path[512], line[128], word[8];
    unsigned long long who;
    int found = -1;
    FILE *f = rt_kept_file("conquistas.txt", path, sizeof path) ? fopen(path, "r") : NULL;
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "%llx %7s", &who, word) == 2 && who == xuid) found = word[0] == 's' || word[0] == 'S';
    fclose(f);
    return found;
}
static void keep_answer(uint64_t xuid, int yes)
{
    char path[512];
    FILE *f = rt_kept_file("conquistas.txt", path, sizeof path) ? fopen(path, "a") : NULL;
    if (!f || fprintf(f, "%016llX %s\n", (unsigned long long)xuid, yes ? "sim" : "nao") < 0) rt_log("[awards] can't write conquistas.txt\n");
    if (f && fclose(f)) rt_log("[awards] can't write conquistas.txt\n");
}

static XAM_OVERLAPPED call;
static uint32_t pressed;
static uint32_t question(uint32_t user)
{
    static const uint16_t title[2][24] = {u"Achievements", u"Conquistas"};
    static const uint16_t text[2][250] = {
        u"Unlock achievements on this Xbox profile?\n\nThis is not an official game. A profile that shows it may get this console banned from Xbox Live.",
        u"Ativar conquistas neste perfil do Xbox?\n\nEste n\u00E3o \u00E9 um jogo oficial. Um perfil que o mostra pode causar o banimento deste console da Xbox Live."};
    static const uint16_t no[2][24] = {u"No achievements", u"Sem conquistas"}, yes[2][28] = {u"Unlock on my profile", u"Ativar no meu perfil"};
    static const uint16_t *buttons[2];
    int l = xsdk_system_language() == XSDK_LANGUAGE_PORTUGUESE;
    buttons[0] = no[l];                      /* the first is the one that is chosen to begin with */
    buttons[1] = yes[l];
    pressed = 0;
    return xsdk_xam_message_box(user, title[l], text[l], buttons, 2, &pressed, &call);
}

static volatile int game_waits;
int achieve_undecided(void)
{
    if (__atomic_load_n(&stage, __ATOMIC_ACQUIRE) == DECIDED) return 0;
    game_waits = 1;
    return 1;
}
static void decided(void) { __atomic_store_n(&stage, DECIDED, __ATOMIC_RELEASE); }

void achieve_step(uint32_t now, int drawing) /* now: ms; drawing: pictures come, so a question can be seen */
{
    static uint64_t who, asked_for, sent;
    static uint32_t next, since, tries, user, in_call, first;
    static int writes, wanted;
    static struct { uint32_t user, id; } list[RULES];
    static struct { uint32_t count; void *list; } request;
    static uint64_t on_its_way;
    if (now - next > 0x80000000u) return;    /* not yet */
    next = now + 100;
    if (in_call) {                           /* the question, or a write */
        uint32_t result = xsdk_xam_wait(&call, 0, NULL);
        if (result == ERROR_IO_INCOMPLETE) {
            if (writes) return;
            if (XamIsUIActive()) since = now;
            else if (now - since > CLOSED && stage != DECIDED) { rt_log("[awards] the question went away without an answer\n"); decided(); }
            return;                          /* its overlapped is still the console's */
        }
        in_call = 0;
        if (writes) {
            if (!result) { sent |= on_its_way; tries = 0; rt_log("[awards] the profile has %u of %u\n", (unsigned)__builtin_popcountll(sent), (unsigned)RULES); }
            else { rt_log("[awards] the console didn't take them: 0x%X, 0x%X\n", (unsigned)result, (unsigned)call.extended_error); next = now + PATIENCE; tries++; }
            return;
        }
        rt_log("[awards] asked: result 0x%X, button %u\n", (unsigned)result, (unsigned)pressed);
        if (!result) keep_answer(asked_for, pressed == 1); /* a question that was only closed comes again next time */
        wanted = !result && pressed == 1;
        decided();
        return;
    }
    uint64_t is;
    user = profile(&is);
    if (stage == START) {
        if (!game_waits) return;             /* it still loads what it begins with */
        if (!first) first = now ? now : 1;
        if (!drawing) { if (now - first > NO_PICTURE) { rt_log("[awards] no picture to ask over\n"); decided(); } return; }
        rt_log("[awards] %.4s, %u of them\n", (const char *)achieve_database, (unsigned)RULES);
        who = is;
        int kept = is ? answer(is) : 0;
        rt_log("[awards] %s\n", !is ? "nobody is signed in: no achievements" : kept < 0 ? "a profile that wasn't asked yet" : kept ? "this profile wants achievements" : "this profile wants none");
        wanted = kept == 1;
        if (kept >= 0) { decided(); return; }
        asked_for = is;
        __atomic_store_n(&stage, ASKING, __ATOMIC_RELEASE);
        since = now;
        return;
    }
    if (stage == ASKING) {
        uint32_t result = question(user);
        if (result == ERROR_IO_PENDING) { in_call = 1; writes = 0; since = now; return; }
        if (now - since < CLOSED) return;    /* another of the console's windows is up */
        rt_log("[awards] can't ask: 0x%X\n", (unsigned)result);
        decided();
        return;
    }
    if (is != who) {                         /* someone else signed in, or out: only who has said yes */
        who = is;
        sent = 0;
        tries = 0;
        wanted = is && answer(is) == 1;
    }
    if (!who || !wanted || tries >= TRIES) { next = now + 1000; return; }
    uint64_t all = ((uint64_t)__atomic_load_n(&told[1], __ATOMIC_ACQUIRE) << 32 | __atomic_load_n(&told[0], __ATOMIC_ACQUIRE)) & ~sent;
    if (!all) return;
    request.count = 0;
    request.list = list;
    for (uint32_t k = 0; k < RULES; k++) if (all >> k & 1) { list[request.count].user = user; list[request.count++].id = k + 1; }
    on_its_way = all;
    xsdk_xam_prepare(&call);
    uint32_t result = xsdk_xam_returned(&call, XMsgStartIORequest(XGI, WRITE_ACHIEVEMENTS, &call, &request, sizeof request));
    if (result == ERROR_IO_PENDING) { in_call = 1; writes = 1; return; }
    if (!result) { sent |= all; return; }
    rt_log("[awards] the console didn't take them: 0x%X\n", (unsigned)result);
    next = now + PATIENCE;
    tries++;
}
#else
int achieve_undecided(void) { return 0; }
void achieve_step(uint32_t now, int drawing) { (void)now; (void)drawing; }
#endif

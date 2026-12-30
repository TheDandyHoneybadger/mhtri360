/* The achievements: a save, the game's tables and its functions as the decomp has them, and what is then won. */
#include "../runtime/achieve.c"
#include <stdarg.h>
#include <stdlib.h>

uint8_t *rt_mem;
uint64_t rt_io_read(uint32_t a, int n) { (void)n; printf("achievements: read of %08X\n", a); exit(1); }
void rt_io_write(uint32_t a, uint64_t v, int n) { (void)n; (void)v; printf("achievements: write to %08X\n", a); exit(1); }
void rt_wrong_access(uint32_t a, int w) { printf("achievements: wrong %08X %d\n", a, w); exit(1); }

enum { BLOCK = 0x80700000, LIST_AT = 0x80710000, RECORDS = 0x80711000, NAMES = 0x80730000, TABLE = 0x80760000 };
static uint8_t flags[3000], progress[512], items[ITEMS], marks[MONSTERS], story, loaded;
static uint32_t award_bits;
static uint32_t text_at = NAMES, monster_names[MONSTERS], item_names[ITEMS];
static char last[256];
void rt_log(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(last, sizeof last, f, a); va_end(a); }
int rt_kept_file(const char *n, char *o, size_t r) { (void)n; (void)o; (void)r; return 0; }
static uint32_t put(const char *s) { uint32_t at = text_at; do rt_w8(text_at++, (uint8_t)*s); while (*s++); return at; }
static void need(int ok, const char *what) { if (!ok) { printf("achievements: %s\n", what); exit(1); } }

void guest_userdata_progress_flag_ck(Ctx *c) { c->r[3] = progress[c->r[3]]; c->r[4] = 0xDEAD; }
void guest_userdata_flag_ck(Ctx *c) { c->r[3] = flags[c->r[3]]; }
void guest_userdata_box_item_ck(Ctx *c) { need(c->r[3] == BLOCK, "the save's items"); c->r[3] = items[c->r[4]]; }
void guest_userdata_award_bit_ck(Ctx *c) { need(c->r[3] == BLOCK, "the save's awards"); c->r[3] = award_bits & 1u << c->r[4]; }
void guest_lb_unlock_cond_ck(Ctx *c) { c->r[3] = c->r[3] <= story; }
void guest_monster_size_crown_get(Ctx *c) { need(loaded, "sizes are asked for only in the village"); c->r[3] = 0xAA00 | (!c->r[4] ? 0 : c->r[4] >= 130 ? 1 : c->r[4] >= 120 ? 2 : c->r[4] <= 90 ? 3 : 0); }
void guest_monster_mark_ck(Ctx *c) { c->r[3] = marks[c->r[3]]; }
void guest_menu_row_table_get(Ctx *c) { c->r[3] = TABLE; }
void guest_str_tbl_33_get(Ctx *c) { need(loaded, "names are asked for only in the village"); c->r[3] = monster_names[c->r[3]]; }
void guest_ItemName__FUs(Ctx *c) { c->r[3] = item_names[c->r[3]]; }
void guest_ai_npc_level_get(Ctx *c) { c->r[3] = c->r[3] >= 5000 ? 30 : 1; }
void guest_ai_skill_mask_get(Ctx *c) { c->r[3] = c->r[3] >= 30 ? 0x3C : 4; }
void orig_lb_award_check_all(Ctx *c) { (void)c; }
void orig_quest_init__FUc(Ctx *c) { c->r[3] = 77; }

static const struct { uint16_t id; uint8_t category; const char *title; } quests[] = { /* the decomp's numbers; two titles changed over */
    {1000, 1, "Harvest \x91Shroom"}, {1001, 1, "A"}, {1002, 1, "B"}, {1004, 1, "Farm Aid"}, {1003, 1, "Guts: It's What's for Dinner"}, {2000, 1, "No Love for Ludroth"},
    {1013, 2, "BIG GAME HUNTING"}, {1014, 2, "Who's the Boss?"}, {1036, 4, "Dragon Lady"}, {2005, 5, "Save Moga Village!"}, {10000, 1, "Farm Aid"},
};
static Ctx c, before;
static void village_comes_up(void) { loaded = 1; hle_lb_award_check_all(&c); loaded = 0; }
static void pictures(int n) { while (n--) achieve_frame(&c); }
static uint64_t bit(int id) { return 1ull << (id - 1); }
static void is(uint64_t want, const char *what) { if (won != want) { printf("achievements: %s: %016llx, not %016llx\n", what, (unsigned long long)won, (unsigned long long)want); exit(1); } }

int main(void)
{
    static const char *names[] = {"Rathian", "Rathalos", "Qurupeco", "Gigginox", "Barioth", "Diablos", "Deviljho", "Barroth", "Uragaan", "Jaggi", "Jaggia", "Great Jaggi",
        "Baggi", "Great Baggi", "Lagiacrus", "Royal Ludroth", "Ludroth", "Gobul", "Agnaktor", "Ceadeus", "Uroktor", "Delex", "Epioth", "Alatreon", "Jhen Mohran"};
    enum { NAMED = sizeof names / sizeof *names };
    rt_mem = rt_reserve();
    need(rt_mem != NULL, "no memory");
    for (uint32_t i = 0; i < sizeof before.r / 4; i++) before.r[i] = i * 0x01010101;
    c = before;
    village_comes_up();
    is(0, "without a save");
    rt_w32(SAVE, BLOCK);
    for (int i = 0; i < MONSTERS; i++) monster_names[i] = i < NAMED ? put(names[i]) : 0;
    for (int i = 0; i < ITEMS; i++) item_names[i] = put(i == 100 ? "GS Codex" : i == 200 ? "Lance Codex" : i ? "Potion" : "");
    for (int i = 0; i < LIST_ROWS; i++) { rt_w8(TABLE + 4 * i, i < NAMED ? i : 9); rt_w8(TABLE + 4 * i + 1, i < 9 || i == 11 || i == 13 || i == 14 || i == 15 || i == 17 || i == 18 ? 1 : i < 20 ? 0 : 2); }
    static const uint16_t skill_flags[] = {0x115, 1, 0x116, 6, 0xFFFF, 0}, skill_items[] = {11, 0x124, 0x14, 0xFFFF, 0, 0};
    for (uint32_t i = 0; i < 6; i++) { rt_w16(SKILL_FLAGS + 2 * i, skill_flags[i]); rt_w16(SKILL_ITEMS + 2 * i, skill_items[i]); }

    village_comes_up();
    is(0, "a new hunter");
    need(!memcmp(&c, &before, sizeof c), "the game's registers are left as they were");
    flags[1003] = 1;                         /* before the list is there: by the numbers */
    pictures(64);
    is(bit(3), "a quest by its number");
    won = 0;
    flags[1003] = 0;

    uint32_t n = sizeof quests / sizeof *quests;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t p = RECORDS + i * 0x400;
        rt_w32(LIST_AT + 4 * i, p);
        for (int k = 0; k < 44 && quests[i].title[k]; k++) rt_w8(p + k, (uint8_t)quests[i].title[k]);
        rt_w16(p + 0x2C, quests[i].id);
        rt_w8(p + 0x8A, quests[i].category);
    }
    rt_w32(QUESTS, LIST_AT);
    rt_w32(QUEST_COUNT, n);
    c.r[3] = 0;
    hle_quest_init__FUc(&c);
    need(c.r[3] == 77, "quest_init's answer");
    flags[1003] = 1;
    pictures(64);
    is(bit(4), "a quest by its title");
    flags[1000] = flags[1001] = flags[1002] = flags[1004] = 1;
    village_comes_up();
    is(bit(2) | bit(3) | bit(4), "one quest of one star is left");
    flags[2000] = flags[1013] = 1;
    pictures(63);
    is(bit(2) | bit(3) | bit(4), "not at every picture");
    pictures(1);
    uint64_t have = bit(2) | bit(3) | bit(4) | bit(5) | bit(6) | bit(7);
    is(have, "all of one star");
    rt_w32(QUEST_COUNT, 0);                  /* the arena's list, or none, takes nothing away */
    hle_quest_init__FUc(&c);
    flags[1014] = 1;
    pictures(64);
    is(have |= bit(8) | bit(9), "two stars");

    story = 6; pictures(64); is(have |= bit(1), "quests of the Guild");
    story = 21; pictures(64); is(have, "the mask isn't there yet");
    story = 22; pictures(64); is(have |= bit(20), "the mask");
    story = 24; pictures(64); is(have |= bit(23), "the camp");
    for (int i = 0x46; i < 0x4A; i++) progress[i] = 1;
    pictures(64); is(have, "four outfits");
    progress[0x4A] = 1; pictures(64); is(have |= bit(27), "all outfits");
    items[100] = 1; pictures(64); is(have, "one codex");
    items[200] = 1; pictures(64); is(have |= bit(28), "all codices");
    rt_w32(BLOCK + COMPANION_SKILLS, 0x3C | 1 << 1 | 1 << 6); pictures(64); is(have, "all skills but one");
    rt_w32(BLOCK + COMPANION_SKILLS, 0x3C | 1 << 1 | 1 << 6 | 1 << 0x14); pictures(64); is(have |= bit(29), "all skills");
    for (int i = 0; i < MONSTERS; i++) marks[i] = i != 6 && i < 23 && i != 22;
    pictures(64); is(have, "one small monster and one large are left");
    marks[22] = 1; pictures(64); is(have |= bit(30), "the small ones");
    marks[6] = 1; pictures(64); is(have |= bit(31), "the large ones, without the city's");
    award_bits = 1 | 1 << 11; pictures(64); is(have |= bit(32) | bit(43), "awards");
    rt_w16(BLOCK + SIZES + 4 * 11 + 2, 119); rt_w16(BLOCK + SIZES + 4 * 1 + 2, 120); rt_w16(BLOCK + SIZES + 4 * 18 + 2, 140); rt_w16(BLOCK + SIZES + 4 * 3 + 2, 80);
    pictures(64); is(have, "crowns wait for the village");
    village_comes_up(); is(have |= bit(50) | bit(57), "a silver crown and a gold one");
    need(!strcmp(rules[49].name, "Rathalos") || strstr(rules[49].name, "Rathalos") != NULL, "whose crown it is");
    printf("%d of %d won, each for what it asks for\n", __builtin_popcountll(won), (int)RULES);
    return 0;
}

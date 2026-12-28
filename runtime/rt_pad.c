/* The controller: the SDK's Wii Remote layer (WPAD) replaced by one that finds an Xbox 360 pad on channel 0 and
 * shows it as a Classic Controller. The game's KPAD library and its own pad code run on top as they are.
 * Buttons go by place, not by letter: the Classic Controller has A on the right and B below, X above and Y on the left.
 * The Remote itself, in the other hand, has one use then: its B, held, opens a pointer over some lists, which its
 * directional pad moves and its A picks with. That is the left stick, held down: the right stick, or the pad, moves the
 * pointer, and the button that is the Classic Controller's A picks.
 * runtime/game.c draws the 360's button of the same place where the game shows one of those. */
#include "rt_sys.h"
#include "gx.h"
#include <stdlib.h>
#ifdef MHTRI360_XENON
#include <xsdk/kernel.h>
#endif

enum { CLASSIC = 2, SAMPLE_BYTES = 0x36, SAMPLE_TICKS = TB_HZ / 200, NO_PAD = -1 };
enum { CL_UP = 1, CL_LEFT = 2, CL_ZR = 4, CL_X = 8, CL_A = 0x10, CL_Y = 0x20, CL_B = 0x40, CL_ZL = 0x80, CL_R = 0x200,
       CL_PLUS = 0x400, CL_HOME = 0x800, CL_MINUS = 0x1000, CL_L = 0x2000, CL_DOWN = 0x4000, CL_RIGHT = 0x8000 };
enum { RC_LEFT = 1, RC_RIGHT = 2, RC_DOWN = 4, RC_UP = 8, RC_B = 0x400, RC_A = 0x800 };

/* The Remote's buttons while its B is held, from the Classic Controller's and the right stick, of 360 */
static uint32_t remote(uint32_t b, int x, int y)
{
    uint32_t r = RC_B;
    if (b & CL_A) r |= RC_A;
    if (b & CL_LEFT || x < -120) r |= RC_LEFT;
    if (b & CL_RIGHT || x > 120) r |= RC_RIGHT;
    if (b & CL_DOWN || y < -120) r |= RC_DOWN;
    if (b & CL_UP || y > 120) r |= RC_UP;
    return r;
}

static struct {
    int connected, dpd, speaker, motor, motor_off;
    uint32_t dpd_format, format, connect_cb[4], extension_cb[4], sampling_cb[4], ring, ring_count, volume;
    int32_t latest;
    uint64_t next, connect_at;
    uint8_t sample[SAMPLE_BYTES];
} pad = {.latest = -1};

static void put16(uint32_t at, int v) { pad.sample[at] = (uint8_t)(v >> 8); pad.sample[at + 1] = (uint8_t)v; }

static void read_pad(void)
{
    uint32_t b = 0, lt = 0, rt = 0, held = 0;
    int stick[4] = {0};
#ifdef MHTRI360_XENON
    INPUT_STATE s;
    static uint64_t absent;
    static const struct { uint16_t from, to; } map[] = {{1, CL_UP}, {2, CL_DOWN}, {4, CL_LEFT}, {8, CL_RIGHT}, {0x10, CL_PLUS}, {0x20, CL_MINUS},
        {0x100, CL_L}, {0x200, CL_R}, {0x1000, CL_B}, {0x2000, CL_A}, {0x4000, CL_Y}, {0x8000, CL_X}};
    uint64_t now = rt_time_base();
    if (now >= absent) { /* asking for a pad that isn't there is slow */
        if (XamInputGetState(0, 0, &s)) absent = now + TB_HZ;
        else {
            for (unsigned i = 0; i < sizeof map / sizeof *map; i++) if (s.gamepad.buttons & map[i].from) b |= map[i].to;
            held = s.gamepad.buttons & 0x40;
            int both = (s.gamepad.buttons & 0xC0) == 0xC0; /* the sticks: a picture for gx_record.c */
            static int were;
            if (both && !were) gx_record_ask();
            if (both != were) {              /* felt in the hands, that it was heard */
                const INPUT_VIBRATION v = {both || pad.motor ? 40000 : 0, both || pad.motor ? 30000 : 0};
                XamInputSetState(0, 0, &v);
            }
            were = both;
            if (both) held = 0;
            lt = s.gamepad.left_trigger;
            rt = s.gamepad.right_trigger;
            const int16_t v[4] = {s.gamepad.thumb_lx, s.gamepad.thumb_ly, s.gamepad.thumb_rx, s.gamepad.thumb_ry};
            for (int i = 0; i < 4; i++) stick[i] = v[i] * 360 / 32768; /* a Classic Controller's reach, of 512 */
        }
    }
#else
    /* tests: MHTRI360_PRESS=n presses the game's A for a quarter of a second, every n seconds */
    static int every = -1;
    if (every < 0) { const char *e = getenv("MHTRI360_PRESS"); every = e ? atoi(e) : 0; }
    if (every && rt_time_base() % (TB_HZ * (uint64_t)every) < TB_HZ / 4) b = CL_A;
    held = getenv("MHTRI360_POINTER") != NULL; /* and this holds the left stick down */
#endif
    if (lt > 60) b |= CL_ZL;
    if (rt > 60) b |= CL_ZR;
    memset(pad.sample, 0, sizeof pad.sample);
    if (held) put16(0, (int)remote(b, stick[2], stick[3]));
    put16(6, 100);                      /* the remote lies still: one g */
    pad.sample[0x28] = CLASSIC;
    put16(0x2A, (int)b);
    for (uint32_t i = 0; i < 4; i++) put16(0x2C + 2 * i, stick[i]);
    pad.sample[0x34] = (uint8_t)lt;
    pad.sample[0x35] = (uint8_t)rt;
}

static uint32_t element(uint32_t format)
{
    switch (format) {
    case 3: case 4: case 5: return 0x32;
    case 6: case 7: case 8: case 11: case 15: return 0x36;
    case 9: return 0x5A;
    case 10: return 0x2E;
    case 12: return 0x34;
    case 13: case 14: return 0x4A;
    default: return 0x2A;
    }
}
static void copy_sample(uint32_t to)
{
    uint32_t n = element(pad.format);
    if (n > SAMPLE_BYTES) n = SAMPLE_BYTES;
    for (uint32_t i = 0; i < n; i++) rt_w8(to + i, pad.sample[i]);
}

void rt_pad_tick(void) /* from the poll: what the Bluetooth interrupts did */
{
    uint64_t now;
    if (!pad.connect_at || (now = rt_time_base()) < pad.next) return;
    pad.next = pad.next + 4 * SAMPLE_TICKS < now ? now + SAMPLE_TICKS : pad.next + SAMPLE_TICKS;
    if (!pad.connected) {
        if (now < pad.connect_at || !pad.connect_cb[0]) return;
        pad.connected = 1;
        rt_log("[pad] a controller on channel 0\n");
        rt_call_back(pad.connect_cb[0], 0, 0);
        return;
    }
    read_pad();
    if (pad.ring) {
        if (++pad.latest >= (int32_t)pad.ring_count) pad.latest = 0;
        copy_sample(pad.ring + (uint32_t)pad.latest * element(pad.format));
    }
    rt_call_back(pad.sampling_cb[0], 0, 0);
}

static int32_t status(uint32_t chan) { return chan == 0 && pad.connected ? 0 : NO_PAD; }
static void result(Ctx *c, int32_t r) { c->r[3] = (uint32_t)r; }
static void tell_now(Ctx *c, uint32_t fn, uint32_t chan, int32_t r) /* callbacks that the SDK calls before it returns */
{
    if (fn) { c->r[3] = chan; c->r[4] = (uint32_t)r; rt_call(c, fn); }
    result(c, r);
}
/* A command to the remote: the answer comes later, or at once if there is none to send it to */
static void command(Ctx *c, uint32_t fn)
{
    uint32_t chan = c->r[3];
    if (status(chan)) { tell_now(c, fn, chan, NO_PAD); return; }
    rt_call_back(fn, chan, 0);
    result(c, 0);
}
static void swap_callback(Ctx *c, uint32_t *list)
{
    uint32_t *at = &list[c->r[3] & 3], old = *at;
    *at = c->r[4];
    c->r[3] = old;
}

void hle_WPADInit(Ctx *c)
{
    (void)c;
    if (!pad.connect_at) { pad.connect_at = rt_time_base() + TB_HZ / 2; pad.volume = 64; }
}
void hle_WPADGetStatus(Ctx *c) { result(c, 3); }
void hle_WPADProbe(Ctx *c)
{
    int32_t s = status(c->r[3]);
    if (c->r[4]) rt_w32(c->r[4], s ? 0xFD : CLASSIC); /* 0xFD: nothing there */
    result(c, s);
}
void hle_WPADSetConnectCallback(Ctx *c) { swap_callback(c, pad.connect_cb); }
void hle_WPADSetExtensionCallback(Ctx *c) { swap_callback(c, pad.extension_cb); }
void hle_WPADSetSamplingCallback(Ctx *c) { swap_callback(c, pad.sampling_cb); }
void hle_WPADGetDataFormat(Ctx *c) { result(c, status(c->r[3]) ? 0 : (int32_t)pad.format); }
void hle_WPADSetDataFormat(Ctx *c)
{
    int32_t s = status(c->r[3]);
    if (!s) pad.format = c->r[4];
    result(c, s);
}
void hle_WPADSetAutoSamplingBuf(Ctx *c)
{
    uint32_t chan = c->r[3], buf = c->r[4], count = c->r[5], n = element(chan ? 0 : pad.format);
    if (buf)
        for (uint32_t i = 0; i < count; i++) {
            for (uint32_t j = 0; j < n; j++) rt_w8(buf + i * n + j, 0);
            rt_w8(buf + i * n + 0x29, status(chan) ? 0xFF : 0xFC); /* no sample yet */
        }
    if (chan) return;
    pad.ring = buf;
    if (buf) { pad.latest = -1; pad.ring_count = count; }
}
void hle_WPADGetLatestIndexInBuf(Ctx *c) { result(c, c->r[3] || pad.latest < 0 ? 0 : pad.latest); }
void hle_wpadCopyCurrentSample(Ctx *c) { if (!status(c->r[3])) copy_sample(c->r[4]); }
void hle_WPADGetInfoAsync(Ctx *c)
{
    uint32_t to = c->r[4];
    if (!status(c->r[3])) {
        const uint32_t flags[6] = {(uint32_t)pad.dpd, (uint32_t)pad.speaker, 1, 0, 0, 4u << 24 | 1u << 16}; /* a full battery, the first light */
        for (uint32_t i = 0; i < 6; i++) rt_w32(to + 4 * i, flags[i]);
    }
    command(c, c->r[5]);
}
void hle_WPADControlMotor(Ctx *c)
{
    int on = c->r[4] != 0;
    if (status(c->r[3]) || (on && pad.motor_off) || on == pad.motor) return;
    pad.motor = on;
#ifdef MHTRI360_XENON
    const INPUT_VIBRATION v = {on ? 40000 : 0, on ? 30000 : 0};
    XamInputSetState(0, 0, &v);
#endif
}
void hle_WPADEnableMotor(Ctx *c) { pad.motor_off = !c->r[3]; }
void hle_WPADIsMotorEnabled(Ctx *c) { result(c, !pad.motor_off); }
void hle_WPADControlLed(Ctx *c) { command(c, c->r[5]); }
void hle_WPADSaveConfig(Ctx *c) { uint32_t fn = c->r[3]; if (fn) { c->r[3] = 0; rt_call(c, fn); } result(c, 1); }
void hle_WPADIsSpeakerEnabled(Ctx *c) { result(c, status(c->r[3]) ? 0 : pad.speaker); }
void hle_WPADControlSpeaker(Ctx *c)
{
    uint32_t chan = c->r[3], cmd = c->r[4], fn = c->r[5];
    if (status(chan) || (!cmd && !pad.speaker)) { tell_now(c, fn, chan, status(chan)); return; }
    if (cmd < 2) pad.speaker = (int)cmd;
    command(c, fn);
}
void hle_WPADGetSpeakerVolume(Ctx *c) { result(c, (int32_t)pad.volume); }
void hle_WPADSetSpeakerVolume(Ctx *c) { pad.volume = (c->r[3] & 255) > 127 ? 127 : c->r[3] & 255; }
void hle_WPADCanSendStreamData(Ctx *c) { result(c, !status(c->r[3])); }
void hle_WPADSendStreamData(Ctx *c) { result(c, status(c->r[3])); } /* the remote's speaker: nothing to play it on */
void hle_WPADGetRadioSensitivity(Ctx *c) { result(c, 100); }
void hle_WPADGetSensorBarPosition(Ctx *c) { result(c, 0); }
void hle_WPADGetDpdSensitivity(Ctx *c) { result(c, 3); }
void hle_WPADIsDpdEnabled(Ctx *c) { result(c, status(c->r[3]) ? 0 : pad.dpd); }
void hle_WPADGetDpdFormat(Ctx *c) { result(c, status(c->r[3]) || !pad.dpd ? 0 : (int32_t)pad.dpd_format); }
void hle_WPADControlDpd(Ctx *c)
{
    uint32_t chan = c->r[3], cmd = c->r[4], fn = c->r[5];
    if (status(chan) || cmd == (pad.dpd ? pad.dpd_format : 0)) { tell_now(c, fn, chan, status(chan)); return; }
    pad.dpd = cmd != 0;
    pad.dpd_format = cmd;
    command(c, fn);
}
void hle_WPADGetAccGravityUnit(Ctx *c) { if (c->r[5]) for (uint32_t i = 0; i < 3; i++) rt_w16(c->r[5] + 2 * i, 100); }
void hle_wpadSendWbcCommand(Ctx *c) { result(c, status(c->r[3]) ? NO_PAD : -2); }
void hle_WPADReadGameData(Ctx *c) { tell_now(c, c->r[7], c->r[3], NO_PAD); } /* the remote's own memory: none */
void hle_WPADWriteGameData(Ctx *c) { tell_now(c, c->r[7], c->r[3], NO_PAD); }

#define NOTHING(name) void hle_##name(Ctx *c) { (void)c; }
#define ZERO(name) void hle_##name(Ctx *c) { c->r[3] = 0; }
NOTHING(WPADRegisterAllocator) NOTHING(WPADSetAutoSleepTime) NOTHING(WPADDisconnect) NOTHING(WPADSetCallbackByKPAD)
ZERO(WPADSetSyncDeviceCallback) ZERO(WPADSetSimpleSyncCallback) ZERO(WPADSetClearDeviceCallback) ZERO(WPADStartSyncDevice)
ZERO(WPADStartFastSimpleSync) ZERO(WPADStopSimpleSync) ZERO(WPADStartClearDevice)

/* Teleport sensor (GV_SENSOR=1): finds out why the game puts the player back
 * at the start of the stage (Civilian Base, r238: standing at -238,2525 and
 * walking back the way she came, the next tick she was at the start).
 *
 * Every live player tick (the attract demo is skipped) it
 *   - logs [POS] four times a second: the entity's position (+0x00: x,
 *     y = height, z), the player's copy (+0x5D0, the MMOVE pv), the entity's
 *     point above it (+0xD0, the MMOVE pos), its velocity (+0x10) and state
 *     word (+0x154);
 *   - keeps the last SN_RING ticks in memory: the entity (0x800 bytes), the
 *     player object (0x3000) and every dword of the game's .data that changed
 *     since the tick before (old and new value);
 *   - when the position moves more than SN_JUMP units in one tick, or the entity
 *     changes, logs [TELEPORT], records SN_AFTER more ticks and writes them all
 *     to gv_teleport_<n>.bin in the run folder (format below);
 *   - near a watch spot (GV_SENSOR_SPOT="x,z,r[;x,z,r...]", default the
 *     r238 spot) arms a jump watch on the entity's position x (+0x00; main.c
 *     gv_watch_jump_arm): the write that moves it 100 units or more is logged
 *     as [WATCHJ] with the host and guest call chain that did it. Not the
 *     player's +0x5D0: the game parks each tick's step there before the new
 *     position, so it jumps twice a tick (r241); the entity's +0x00 never
 *     jumped in the attract demo (r242). Writes to that page run slower while
 *     it is armed, so it is only armed there.
 *
 * gv_teleport_<n>.bin: a 64-byte header (magic "GVTP", version 1, slot count,
 * the slot that saw the jump, entity size, player size, .data VA and size),
 * the whole .data as it is at the dump, then per slot oldest first: a 32-byte
 * slot header (magic "SLOT", tick, ms, player, entity, changes, changes lost),
 * the entity, the player object and the changes as (offset, old, new) dwords.
 * tools/sensor/teleport.py reads it. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include "gv_mods.h"

void gv_watch_jump_arm(uint32_t va, float min_change);   /* main.c */
void gv_watch_disarm(void);                              /* main.c */

#define SN_RING       240          /* ticks kept: 4 s at 60 */
#define SN_AFTER      60           /* ticks recorded after a jump */
#define SN_JUMP       200.0f       /* units in one tick that count as a jump
                                      (GV_SENSOR_JUMP overrides it, for tests) */
#define SN_MAX_DUMPS  4
#define SN_MAX_CHG    12288        /* .data changes kept per tick */
#define SN_EN_SIZE    0x800u
#define SN_PL_SIZE    0x3000u
#define SN_DATA_VA    0x00200420u  /* XBE .data */
#define SN_DATA_SIZE  0x0008C108u
#define SN_DATA_WORDS (SN_DATA_SIZE / 4)
#define SN_MAX_SPOTS  8

#define PL_ENTITY        0x008u
#define EN_POS           0x000u   /* x, y = height, z */
#define PL_FEET          0x5D0u   /* the same, but also each tick's step for a moment */
#define PL_REPLAY_SOURCE 0x550u
#define EN_PLAYER_SLOT   0x18Cu

typedef struct { uint32_t off, old, now; } sn_chg;

typedef struct {
    uint32_t tick;
    uint64_t ms;
    uint32_t player, entity, nchg, lost;
    uint8_t en[SN_EN_SIZE];
    uint8_t pl[SN_PL_SIZE];
    sn_chg chg[SN_MAX_CHG];
} sn_slot;

static struct {
    int on;
    int demo;                     /* GV_SENSOR_DEMO=1 (tests): the attract demo too */
    sn_slot *ring;
    uint32_t *data_prev;
    int have_prev;
    uint32_t ticks;
    uint64_t last_ms;
    float last[3];
    uint32_t last_entity;
    int post;                     /* ticks still to record after a jump */
    uint32_t jump_tick;
    int dumps;
    float jump;
    int armed;
    uint32_t watch_off;           /* GV_SENSOR_WATCH: entity offset watched */
    float watch_min;              /* GV_SENSOR_WATCH_MIN: change reported (tests) */
    int nspots;
    float spot[SN_MAX_SPOTS][3];  /* x, z, radius */
} g_sn = { -1 };

static void *host(uint32_t va)
{
    return (void *)((uintptr_t)g_xbox_mem_offset + va);
}

static int sn_guest_ptr(uint32_t p)
{
    return p >= 0x00010000u && p < 0x04000000u;
}

static void sn_init(void)
{
    const char *v = getenv("GV_SENSOR"), *s;
    g_sn.on = v && *v && strcmp(v, "0") != 0;
    if (!g_sn.on)
        return;
    g_sn.ring = (sn_slot *)calloc(SN_RING, sizeof(sn_slot));
    g_sn.data_prev = (uint32_t *)malloc(SN_DATA_SIZE);
    if (!g_sn.ring || !g_sn.data_prev) {
        fprintf(stderr, "[SENSOR] out of memory, off\n");
        g_sn.on = 0;
        return;
    }
    s = getenv("GV_SENSOR_WATCH");
    g_sn.watch_off = s && *s ? (uint32_t)strtoul(s, NULL, 16) : 0x000u;
    s = getenv("GV_SENSOR_WATCH_MIN");
    g_sn.watch_min = s && *s ? (float)atof(s) : 100.0f;
    s = getenv("GV_SENSOR_JUMP");
    g_sn.jump = s && *s ? (float)atof(s) : SN_JUMP;
    s = getenv("GV_SENSOR_DEMO");
    g_sn.demo = s && *s && strcmp(s, "0") != 0;
    s = getenv("GV_SENSOR_SPOT");
    if (!s || !*s)
        s = "-235,2528,300";
    while (*s && g_sn.nspots < SN_MAX_SPOTS) {
        float x, z, r;
        if (sscanf(s, "%f,%f,%f", &x, &z, &r) == 3) {
            g_sn.spot[g_sn.nspots][0] = x;
            g_sn.spot[g_sn.nspots][1] = z;
            g_sn.spot[g_sn.nspots][2] = r;
            g_sn.nspots++;
        }
        s = strchr(s, ';');
        if (!s)
            break;
        s++;
    }
    fprintf(stderr, "[SENSOR] on: %d ticks kept, jump > %.0f units, %d watch spot(s)",
            SN_RING, g_sn.jump, g_sn.nspots);
    for (int i = 0; i < g_sn.nspots; i++)
        fprintf(stderr, " (%.0f,%.0f r %.0f)", g_sn.spot[i][0], g_sn.spot[i][1], g_sn.spot[i][2]);
    fprintf(stderr, "\n");
}

static void sn_dump(void)
{
    char name[64];
    FILE *f;
    uint32_t n = g_sn.ticks < SN_RING ? g_sn.ticks : SN_RING;
    uint32_t first = g_sn.ticks - n;
    struct {
        uint32_t magic, version, slots, jump_slot;
        uint32_t en_size, pl_size, data_va, data_size;
        uint32_t pad[8];
    } h;
    snprintf(name, sizeof(name), "gv_teleport_%d.bin", g_sn.dumps);
    if (!(f = fopen(name, "wb"))) {
        fprintf(stderr, "[TELEPORT] could not write %s\n", name);
        return;
    }
    memset(&h, 0, sizeof(h));
    h.magic = 0x50545647u;   /* "GVTP" */
    h.version = 1;
    h.slots = n;
    h.jump_slot = g_sn.jump_tick - first;
    h.en_size = SN_EN_SIZE;
    h.pl_size = SN_PL_SIZE;
    h.data_va = SN_DATA_VA;
    h.data_size = SN_DATA_SIZE;
    fwrite(&h, sizeof(h), 1, f);
    fwrite(host(SN_DATA_VA), 1, SN_DATA_SIZE, f);
    for (uint32_t t = first; t < g_sn.ticks; t++) {
        const sn_slot *s = &g_sn.ring[t % SN_RING];
        struct { uint32_t magic, tick; uint64_t ms; uint32_t player, entity, nchg, lost; } sh;
        sh.magic = 0x544F4C53u;   /* "SLOT" */
        sh.tick = s->tick;
        sh.ms = s->ms;
        sh.player = s->player;
        sh.entity = s->entity;
        sh.nchg = s->nchg;
        sh.lost = s->lost;
        fwrite(&sh, sizeof(sh), 1, f);
        fwrite(s->en, 1, SN_EN_SIZE, f);
        fwrite(s->pl, 1, SN_PL_SIZE, f);
        fwrite(s->chg, sizeof(sn_chg), s->nchg, f);
    }
    fclose(f);
    fprintf(stderr, "[TELEPORT] wrote %s (%u ticks, the jump at slot %u)\n", name, n, h.jump_slot);
    fflush(stderr);
    g_sn.dumps++;
}

static void sn_record(uint32_t player, uint32_t e, uint64_t ms)
{
    sn_slot *s = &g_sn.ring[g_sn.ticks % SN_RING];
    const uint32_t *cur = (const uint32_t *)host(SN_DATA_VA);
    s->tick = g_sn.ticks;
    s->ms = ms;
    s->player = player;
    s->entity = e;
    memcpy(s->en, host(e), SN_EN_SIZE);
    memcpy(s->pl, host(player), SN_PL_SIZE);
    s->nchg = 0;
    s->lost = 0;
    if (!g_sn.have_prev) {
        memcpy(g_sn.data_prev, cur, SN_DATA_SIZE);
        g_sn.have_prev = 1;
    } else {
        for (uint32_t i = 0; i < SN_DATA_WORDS; i++) {
            uint32_t now = cur[i];
            if (now != g_sn.data_prev[i]) {
                if (s->nchg < SN_MAX_CHG) {
                    s->chg[s->nchg].off = i * 4;
                    s->chg[s->nchg].old = g_sn.data_prev[i];
                    s->chg[s->nchg].now = now;
                    s->nchg++;
                } else {
                    s->lost++;
                }
                g_sn.data_prev[i] = now;
            }
        }
    }
    g_sn.ticks++;
}

static void sn_watch(uint32_t e, float x, float z)
{
    int close_by = 0, inside = 0;
    for (int i = 0; i < g_sn.nspots; i++) {
        float dx = x - g_sn.spot[i][0], dz = z - g_sn.spot[i][1];
        float d = sqrtf(dx * dx + dz * dz);
        if (d < g_sn.spot[i][2])
            inside = 1;
        if (d < g_sn.spot[i][2] + 50.0f)
            close_by = 1;
    }
    if (inside && !g_sn.armed) {
        gv_watch_jump_arm(e + g_sn.watch_off, g_sn.watch_min);
        g_sn.armed = 1;
        fprintf(stderr, "[SENSOR] watch armed on entity +0x%X (0x%08X) at (%.1f,%.1f)\n",
                g_sn.watch_off, e + g_sn.watch_off, x, z);
    } else if (!close_by && g_sn.armed) {
        gv_watch_disarm();
        g_sn.armed = 0;
        fprintf(stderr, "[SENSOR] watch off at (%.1f,%.1f)\n", x, z);
    }
}

void gv_sensor_tick(uint32_t player)
{
    uint32_t e;
    uint64_t ms;
    float x, y, z;

    if (g_sn.on < 0)
        sn_init();
    if (!g_sn.on || !sn_guest_ptr(player) || !sn_guest_ptr(e = MEM32(player + PL_ENTITY)))
        return;
    if (MEM32(player + PL_REPLAY_SOURCE) != 0 && MEM32(e + EN_PLAYER_SLOT) == 0 && !g_sn.demo)
        return;   /* attract demo */
    ms = GetTickCount64();
    x = MEMF(e + EN_POS);
    y = MEMF(e + EN_POS + 4);
    z = MEMF(e + EN_POS + 8);
    sn_record(player, e, ms);

    if (g_sn.ticks % 15 == 0)
        fprintf(stderr, "[POS] ms=%llu pos=%.1f,%.1f,%.1f feet=%.1f,%.1f,%.1f point=%.1f,%.1f,%.1f "
                "v=%.2f,%.2f,%.2f state=%u watch=%d\n", (unsigned long long)ms, x, y, z,
                MEMF(player + PL_FEET), MEMF(player + PL_FEET + 4), MEMF(player + PL_FEET + 8),
                MEMF(e + 0xD0), MEMF(e + 0xD4), MEMF(e + 0xD8),
                MEMF(e + 0x10), MEMF(e + 0x14), MEMF(e + 0x18), MEM32(e + 0x154), g_sn.armed);

    if (g_sn.post) {
        if (--g_sn.post == 0)
            sn_dump();
    } else if (g_sn.last_ms && ms - g_sn.last_ms < 500 && g_sn.dumps < SN_MAX_DUMPS) {
        float dx = x - g_sn.last[0], dy = y - g_sn.last[1], dz = z - g_sn.last[2];
        float d = sqrtf(dx * dx + dy * dy + dz * dz);
        if (d > g_sn.jump || e != g_sn.last_entity) {
            fprintf(stderr, "[TELEPORT] #%d ms=%llu tick=%u from %.1f,%.1f,%.1f to %.1f,%.1f,%.1f "
                    "(%.0f units) entity %08X -> %08X player %08X\n", g_sn.dumps,
                    (unsigned long long)ms, g_sn.ticks - 1, g_sn.last[0], g_sn.last[1],
                    g_sn.last[2], x, y, z, d, g_sn.last_entity, e, player);
            fflush(stderr);
            g_sn.post = SN_AFTER;
            g_sn.jump_tick = g_sn.ticks - 1;
        }
    }
    g_sn.last_ms = ms;
    g_sn.last[0] = x;
    g_sn.last[1] = y;
    g_sn.last[2] = z;
    g_sn.last_entity = e;
    sn_watch(e, x, z);
}

/* From the pad poll, in menus too: a watch left armed when the player ticks
 * stop (quit to the menu at the spot) would keep its page read-only while the
 * heap is reused, so it goes after a second without one. */
void gv_sensor_idle(void)
{
    if (g_sn.on > 0 && g_sn.armed && GetTickCount64() - g_sn.last_ms > 1000) {
        gv_watch_disarm();
        g_sn.armed = 0;
        fprintf(stderr, "[SENSOR] watch off: no player tick for a second\n");
    }
}

/* ── Ground query capture ─────────────────────────────────────────────
 * r245: at the spot the fallback ground check (sub_0001FFA0, returning to
 * 0x1FFCC) asks the stage's ground query (vtable +0x74, sub_0002C450 ->
 * sub_0007C5E0(result, pos, 4.5)) and it finds nothing, so after 60 ticks the
 * player update (sub_00020CC0) respawns her at the start. Whether the
 * original code finds nothing there too is checked offline: with the sensor
 * armed near a spot, the guest memory and registers are copied at that call's
 * entry and written out with the recomp's answer, once for a call that finds
 * ground (gv_gq_hit.bin, the control) and once for one that does not
 * (gv_gq_miss.bin). tools/sensor/gq_run.c runs the original
 * x86 code of the query on the copy, natively in a 32-bit process.
 *
 * File: a 192-byte header of dwords (0 magic "GVGQ", 1 version, 2 the
 * recomp's eax, 3 region count, 4 esp, 5 ecx, 6 ebx, 7 esi, 8 edi, 9 fpu
 * control word, 10 function, 11 return address, 12 result pointer, 13
 * position pointer, 14 the third argument, 15-17 the position as floats,
 * 18-33 the result struct as the recomp left it, 34 the respawn timer
 * (player +0x48) at the call), the regions as (va, size)
 * pairs, then their bytes. Memory is as it was at the call's entry. */
#define GQ_FN      0x0007C5E0u
#define GQ_CALLER  0x0001FFCCu
#define GQ_MEM_END 0x04000000u
#define GQ_MAX_REG 512

static struct {
    int cur;                      /* this call is the fallback check's, in a spot */
    int pending;                  /* memory copied at entry, result not seen yet */
    int last_missed;
    int have_hit, have_miss;
    uint32_t r[13];               /* esp ecx ebx esi edi fpcw fn ret res pos prm + 2 spare */
    float p[3];
    uint8_t *mem;
    size_t used;
    int nreg;
    uint32_t reg[GQ_MAX_REG][2];
} g_gq;

static void gq_copy(void)
{
    uintptr_t base = (uintptr_t)g_xbox_mem_offset;
    uint32_t va = 0x00010000u;
    if (!g_gq.mem && !(g_gq.mem = (uint8_t *)malloc(GQ_MEM_END)))
        return;
    g_gq.used = 0;
    g_gq.nreg = 0;
    while (va < GQ_MEM_END && g_gq.nreg < GQ_MAX_REG) {
        MEMORY_BASIC_INFORMATION mi;
        uint32_t end;
        if (!VirtualQuery((void *)(base + va), &mi, sizeof(mi)))
            break;
        end = (uint32_t)((uintptr_t)mi.BaseAddress + mi.RegionSize - base);
        if (end > GQ_MEM_END || end <= va)
            end = GQ_MEM_END;
        if (mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
            memcpy(g_gq.mem + g_gq.used, (void *)(base + va), end - va);
            g_gq.reg[g_gq.nreg][0] = va;
            g_gq.reg[g_gq.nreg][1] = end - va;
            g_gq.nreg++;
            g_gq.used += end - va;
        }
        va = end;
    }
}

static void gq_write(const char *name, uint32_t eax_now)
{
    FILE *f = fopen(name, "wb");
    uint32_t h[48];
    if (!f) {
        fprintf(stderr, "[SENSOR] could not write %s\n", name);
        return;
    }
    memset(h, 0, sizeof(h));
    h[0] = 0x51475647u;   /* "GVGQ" */
    h[1] = 1;
    h[2] = eax_now;
    h[3] = (uint32_t)g_gq.nreg;
    memcpy(&h[4], g_gq.r, 11 * 4);
    h[34] = g_gq.r[11];
    memcpy(&h[15], g_gq.p, 12);
    memcpy(&h[18], host(g_gq.r[8]), 16 * 4);   /* the result struct, as returned */
    fwrite(h, sizeof(h), 1, f);
    fwrite(g_gq.reg, 8, (size_t)g_gq.nreg, f);
    fwrite(g_gq.mem, 1, g_gq.used, f);
    fclose(f);
    fprintf(stderr, "[SENSOR] wrote %s: ground query at %.2f,%.2f,%.2f returned %u, "
            "respawn timer %u (%d regions, %zu MB)\n", name, g_gq.p[0], g_gq.p[1], g_gq.p[2],
            eax_now, g_gq.r[11], g_gq.nreg, g_gq.used >> 20);
    fflush(stderr);
}

void gv_sensor_gq(uint32_t va, int is_exit)
{
    if (va != GQ_FN || g_sn.on <= 0)
        return;
    if (!is_exit) {
        uint32_t pos;
        g_gq.cur = g_sn.armed && MEM32(g_esp) == GQ_CALLER;
        if (!g_gq.cur || (g_gq.have_hit && g_gq.have_miss) || g_gq.pending)
            return;
        /* The miss wanted is the one that runs the respawn timer (player
         * +0x48, sub_00020CC0) while she stands or walks (entity +0x154 is
         * 0-2; r245): the timer also counts in the air (r247, a jump in the
         * attract demo). esi is still the player, from sub_0001FFA0. */
        if (g_gq.have_hit) {
            uint32_t en = MEM32(g_esi + PL_ENTITY);
            if (!g_gq.last_missed || MEM32(g_esi + 0x48) < 2 || !sn_guest_ptr(en) ||
                    MEM32(en + 0x154) > 2)
                return;
        }
        pos = MEM32(g_esp + 8);
        g_gq.r[0] = g_esp;
        g_gq.r[1] = g_ecx;
        g_gq.r[2] = g_ebx;
        g_gq.r[3] = g_esi;
        g_gq.r[4] = g_edi;
        g_gq.r[5] = g_fp_control_word;
        g_gq.r[6] = GQ_FN;
        g_gq.r[7] = MEM32(g_esp);
        g_gq.r[8] = MEM32(g_esp + 4);
        g_gq.r[9] = pos;
        g_gq.r[10] = MEM32(g_esp + 12);
        g_gq.r[11] = MEM32(g_esi + 0x48);   /* respawn timer */
        g_gq.p[0] = MEMF(pos);
        g_gq.p[1] = MEMF(pos + 4);
        g_gq.p[2] = MEMF(pos + 8);
        gq_copy();
        g_gq.pending = g_gq.mem != NULL;
        return;
    }
    if (!g_gq.cur)
        return;
    g_gq.cur = 0;
    g_gq.last_missed = g_eax == 0;
    if (!g_gq.pending)
        return;
    g_gq.pending = 0;
    if (g_eax && !g_gq.have_hit) {
        g_gq.have_hit = 1;
        gq_write("gv_gq_hit.bin", g_eax);
    } else if (!g_eax && !g_gq.have_miss) {
        g_gq.have_miss = 1;
        gq_write("gv_gq_miss.bin", g_eax);
    }
}

/* GV_VOICELOG=1: every APU voice event, as the APU sees the guest's
 * requests: N on, R release, O off, P/U pause/unpause, T idle notification
 * ("[VOICE] <ms> <op> <voice>"). For sounds that keep playing after the
 * game should have stopped them (the jetpack, dead enemies): a voice that
 * gets R or O is the APU's to end; one that gets neither, the game's. */
extern void (*volatile g_apu_voice_event_hook)(char op, unsigned voice);
static uint64_t g_voicelog_t0;

/* A voice on (and release, pause) arrives on the guest thread that asked
 * (the APU's MMIO trap), so its guest stack says who: the first return
 * addresses into code on it, innermost first. */
static void voicelog(char op, unsigned voice)
{
    static volatile LONG n;
    char chain[200];
    size_t k = 0;
    chain[0] = 0;
    if (InterlockedIncrement(&n) > 400000)
        return;
    if (op == 'N' || op == 'R' || op == 'P') {
        int found = 0;
        for (int i = 0; i < 160 && found < 14; i++) {
            uint32_t a = g_esp + 4u * (uint32_t)i, r;
            if (a < 0x10000u || a >= 0x04000000u)
                break;
            r = MEM32(a);
            /* .text and the XDK libraries, right after a call instruction
             * (E8 rel32, or FF /2: ff d0, ff 50 xx, ff 90 xxxxxxxx, ff 15 m32) */
            if (r >= 0x00011006u && r < 0x001B4B94u
                    && (MEM8(r - 5) == 0xE8
                        || (MEM8(r - 2) == 0xFF && (MEM8(r - 1) & 0xF8) == 0xD0)
                        || (MEM8(r - 3) == 0xFF && (MEM8(r - 2) & 0xF8) == 0x50)
                        || (MEM8(r - 6) == 0xFF && ((MEM8(r - 5) & 0xF8) == 0x90 || MEM8(r - 5) == 0x15)))) {
                k += (size_t)snprintf(chain + k, sizeof(chain) - k, " %06X", r);
                found++;
                if (k >= sizeof(chain) - 8)
                    break;
            }
        }
    }
    fprintf(stderr, "[VOICE] %llu %c %u%s\n",
            (unsigned long long)(GetTickCount64() - g_voicelog_t0), op, voice, chain);
    {
        extern void gv_snd_watch(void);   /* recomp_manual.c */
        gv_snd_watch();
    }
}

void gv_voicelog_init(void)
{
    if (!getenv("GV_VOICELOG"))
        return;
    g_voicelog_t0 = GetTickCount64();
    g_apu_voice_event_hook = voicelog;
    fprintf(stderr, "[VOICE] logging APU voice events\n");
}

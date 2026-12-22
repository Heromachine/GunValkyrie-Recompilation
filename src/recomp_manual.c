/* Title-specific overrides belong here after their Xbox behavior is measured. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* The host controller layer (xboxrecomp src/input) behind the XInput
 * overrides below. It pulls in windows.h as well. */
#include "xinput_xbox.h"

/* Windows headers must precede the generated register aliases. */
#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include "mods/gv_mods.h"
static void gv_task_probe(void);

extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* Gated startup probes selected by config/trace-functions.json. Counts are
 * per address so a hot function cannot hide a later stage. */
static int gv_trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("GV_TRACE_STARTUP") != NULL;
    return enabled;
}

static struct { const char *event; const char *name; uint32_t va, esp, eax, ecx, esi; } gv_evring[64];
static unsigned gv_evhead;

static void gv_ring_push(const char *event, const char *name, uint32_t va)
{
    unsigned k = gv_evhead++ % 64;
    gv_evring[k].event = event; gv_evring[k].name = name; gv_evring[k].va = va;
    gv_evring[k].esp = esp; gv_evring[k].eax = eax; gv_evring[k].ecx = ecx; gv_evring[k].esi = esi;
}

static void gv_trace_event(const char *event, const char *name, uint32_t va)
{
    static struct { uint32_t va; const char *event; uint64_t count; uint32_t last_ecx; } slots[512];
    if (!gv_trace_enabled())
        return;
    gv_ring_push(event, name, va);
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
        if (slots[i].event == NULL ||
            (slots[i].va == va && strcmp(slots[i].event, event) == 0)) {
            slots[i].va = va;
            slots[i].event = event;
            uint64_t count = ++slots[i].count;
            uint32_t changed = (strcmp(event, "enter") == 0 && slots[i].last_ecx != ecx);
            slots[i].last_ecx = ecx;
            if (count <= 12 || (count & (count - 1)) == 0 || changed)
                fprintf(stderr, "[GVTRACE] %s %s va=0x%08X n=%llu esp=0x%08X eax=0x%08X ecx=0x%08X%s\n",
                        event, name, va, (unsigned long long)count, esp, eax, ecx, changed ? " ECXCHG" : "");
            return;
        }
    }
}

/* sub_00012970 walks a node list through a pointer to a link slot. Report the
 * first slot whose content is neither null nor a plausible guest pointer. */
static void gv_check_list_slot(uint32_t va)
{
    static int reported;
    static struct { uint32_t slot, link, ret, ecx; } ring[16];
    static unsigned head;
    if (va != 0x00012970 || reported || !gv_trace_enabled())
        return;
    uint32_t slot = MEM32(esp + 4), link = MEM32(slot);
    ring[head % 16].slot = slot; ring[head % 16].link = link;
    ring[head % 16].ret = MEM32(esp); ring[head % 16].ecx = ecx;
    head++;
    if (link != 0 && (link < 0x10000u || link >= 0x08000000u)) {
        reported = 1;
        fprintf(stderr, "[GVBADLINK] slot=0x%08X link=0x%08X ret=0x%08X ecx=0x%08X\n",
                slot, link, MEM32(esp), ecx);
        for (unsigned i = gv_evhead > 40 ? gv_evhead - 40 : 0; i < gv_evhead; i++)
            fprintf(stderr, "[GVBADLINK] ev %s %s esp=0x%08X eax=0x%08X ecx=0x%08X esi=0x%08X\n",
                    gv_evring[i % 64].event, gv_evring[i % 64].name, gv_evring[i % 64].esp,
                    gv_evring[i % 64].eax, gv_evring[i % 64].ecx, gv_evring[i % 64].esi);
        /* Follow the sibling chain of the frame that went bad. */
        {
            uint32_t prev = ring[(head - 2) % 16].link, n = prev;
            for (int k = 0; k < 40 && n != 0 && n >= 0x10000u && n < 0x08000000u; k++) {
                fprintf(stderr, "[GVBADLINK] chain[%d] node=0x%08X vtbl=0x%08X next=0x%08X child=0x%08X flags=0x%08X\n",
                        k, n, MEM32(n), MEM32(n + 4), MEM32(n + 8), MEM32(n + 12));
                n = MEM32(n + 4);
            }
            fprintf(stderr, "[GVBADLINK] chain ended at 0x%08X\n", n);
        }
        /* Who points at the fake node? Slot-8 is the node address. */
        uint32_t fake = slot - 8, found = 0;
        for (uint32_t addr = 0x1000; addr < 0x04000000u && found < 12; addr += 4) {
            if (MEM32(addr) == fake) {
                found++;
                fprintf(stderr, "[GVBADLINK] holder addr=0x%08X (node=0x%08X if next, vtbl=0x%08X)"
                        " [addr-4]=0x%08X [addr+4]=0x%08X\n",
                        addr, addr - 4, MEM32(addr - 4), MEM32(addr - 4), MEM32(addr + 4));
            }
        }
        for (unsigned i = head > 16 ? head - 16 : 0; i < head; i++)
            fprintf(stderr, "[GVBADLINK] hist slot=0x%08X link=0x%08X ret=0x%08X ecx=0x%08X"
                    " link+0=0x%08X +4=0x%08X +8=0x%08X +C=0x%08X\n",
                    ring[i % 16].slot, ring[i % 16].link, ring[i % 16].ret, ring[i % 16].ecx,
                    MEM32(ring[i % 16].link), MEM32(ring[i % 16].link + 4),
                    MEM32(ring[i % 16].link + 8), MEM32(ring[i % 16].link + 12));
    }
}

/* GV_DRAWCHAIN=1: tally the guest call chains reaching the D3D indexed draw
 * sub_0019F4C0 (args: primitive, index count, index data). The chain is the
 * guest stack words that are return addresses (preceded by a call), the same
 * scan an xemu gdb capture can make, so the two sides compare directly.
 * Needs 0x0019F4C0 in config/trace-functions.json. */
static int gv_is_ret(uint32_t v)
{
    if (v < 0x11000u || v >= 0x1A9000u)
        return 0;
    return MEM8(v - 5) == 0xE8 ||
           (MEM8(v - 3) == 0xFF && (MEM8(v - 2) & 0x38) == 0x10) ||
           (MEM8(v - 2) == 0xFF && (MEM8(v - 1) & 0x38) == 0x10);
}

static void gv_draw_chain(uint32_t va)
{
    static int enabled = -1;
    static struct { uint32_t chain[5]; uint64_t n; } slots[256];
    static uint64_t calls;
    if (enabled < 0)
        enabled = getenv("GV_DRAWCHAIN") != NULL;
    if (!enabled || va != 0x0019F4C0u)
        return;
    uint32_t chain[5] = {0};
    int k = 0;
    for (int i = 0; i < 96 && k < 5; i++) {
        uint32_t v = MEM32(esp + i * 4);
        if (gv_is_ret(v))
            chain[k++] = v;
    }
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        if (slots[i].n == 0 || memcmp(slots[i].chain, chain, sizeof(chain)) == 0) {
            memcpy(slots[i].chain, chain, sizeof(chain));
            slots[i].n++;
            break;
        }
    }
    if ((++calls % 20000) == 0) {
        fprintf(stderr, "[DRAWCHAIN] after %llu draws\n", (unsigned long long)calls);
        for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]) && slots[i].n; i++)
            fprintf(stderr, "[DRAWCHAIN] n=%llu chain=%06X %06X %06X %06X %06X\n",
                    (unsigned long long)slots[i].n, slots[i].chain[0], slots[i].chain[1],
                    slots[i].chain[2], slots[i].chain[3], slots[i].chain[4]);
        fflush(stderr);
    }
}

/* GV_COLLLOG=1: first 300 ground queries sub_0007C5E0(result, pos, param)
 * with their results, in the format of the xemu gdb capture so the two logs
 * diff call by call. Needs 0x0007C5E0 in config/trace-functions.json. */
static void gv_colllog(uint32_t va, int is_exit)
{
    static int enabled = -1;
    static unsigned n;
    static uint32_t res;
    if (enabled < 0)
        enabled = getenv("GV_COLLLOG") != NULL;
    if (!enabled || va != 0x0007C5E0u || n > 300)
        return;
    if (!is_exit) {
        uint32_t pos = MEM32(esp + 8);
        res = MEM32(esp + 4);
        fprintf(stderr, "[GVCOLL] #%u caller=%06X pos=(%.4f,%.4f,%.4f) prm=%08X\n", n,
                MEM32(esp), MEMF(pos), MEMF(pos + 4), MEMF(pos + 8), MEM32(esp + 12));
        n++;
    } else {
        fprintf(stderr, "[GVCOLL] #%u ret eax=%u res=", n - 1, eax);
        for (int k = 0; k < 16; k++)
            fprintf(stderr, "%.4g%s", MEMF(res + k * 4), k < 15 ? " " : "\n");
    }
}

/* GV_SNDLOG=1: the sound manager's worker job (sub_0010BEB0: open bank,
 * start async read, poll sub_0013F810 until it stops returning 2, build the
 * cues) and the main-thread wait for it (sub_0010CA70 waits on +0x50 while
 * +0x48 is set). New game froze on "Now loading" in that wait. Each line has
 * the host thread id; the poll is counted, not logged. Needs these VAs in
 * config/trace-functions.json. */
void gv_watch_arm(void);
void gv_watch_arm_at(uint32_t va);

static LARGE_INTEGER g_adx_entry;   /* GV_ADXRATE: last ADX server entry */

static void gv_sndlog(uint32_t va, int is_exit)
{
    if (!is_exit && va == 0x0010BEB0u)
        if (!getenv("GV_WATCHW_LATE"))
            gv_watch_arm();   /* GV_WATCHW: sound job start */
    if (is_exit && va == 0x00145AB0u && getenv("GV_ADXRATE")) {
        /* How long one pass of the ADX server takes (entry to exit); a pass
         * that runs past the next vblank makes BlockUntilVerticalBlank, which
         * clears its event before waiting, miss that vblank. */
        static LARGE_INTEGER freq;
        static double busy_ms, worst_ms;
        static unsigned passes;
        LARGE_INTEGER now;
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        double ms = (double)(now.QuadPart - g_adx_entry.QuadPart) * 1000.0 / freq.QuadPart;
        busy_ms += ms;
        if (ms > worst_ms) worst_ms = ms;
        if (++passes >= 60) {
            fprintf(stderr, "[ADXRATE] server pass avg %.2f ms, worst %.1f ms\n",
                    busy_ms / passes, worst_ms);
            busy_ms = worst_ms = 0;
            passes = 0;
        }
    }
    if (!is_exit && va == 0x00145AB0u)
        QueryPerformanceCounter(&g_adx_entry);
    if (va == 0x0010D270u && getenv("GV_SFXLOG")) {
        /* Stage bank request (Ghidra): bank must be < MEM32(0x225380). */
        if (!is_exit)
            fprintf(stderr, "[SFX] bank request %d (bank count %d) caller=%06X\n",
                    (int)MEM32(esp + 4), (int)MEM32(0x225380), MEM32(esp));
        else
            fprintf(stderr, "[SFX] bank request returns %08X\n", eax);
        return;
    }
    if ((va == 0x0010C2A0u || va == 0x0010C340u) && getenv("GV_SFXLOG")) {
        /* Per-cue tally for the two play entry points (Ghidra: 0x10C2A0
         * plays a 2D cue, 0x10C340 a 3D one via sub_0010DE60; cue id is
         * the second argument, result <0 = dropped: -9 not in the wave
         * table, -2 no sound manager, -11 bad channel). Printed every 10 s
         * as "cue:requests/failed[last error]". */
        static __thread uint32_t t_cue[2];
        static unsigned req[2][512], fail[2][512];
        static uint32_t last_err[2][512];
        static ULONGLONG since;
        int k = va == 0x0010C340u;
        if (!is_exit) {
            t_cue[k] = MEM32(esp + 8) & 511;
            req[k][t_cue[k]]++;
        } else if ((int32_t)eax < 0) {
            fail[k][t_cue[k]]++;
            last_err[k][t_cue[k]] = eax;
        }
        if (GetTickCount64() - since >= 10000) {
            since = GetTickCount64();
            for (int p = 0; p < 2; p++) {
                char line[2048];
                int o = snprintf(line, sizeof line, "[SFXCUE] %s:", p ? "3D" : "2D");
                for (int c = 0; c < 512 && o < (int)sizeof line - 32; c++)
                    if (req[p][c])
                        o += snprintf(line + o, sizeof line - o, " %X:%u/%u%s", c, req[p][c],
                                      fail[p][c], fail[p][c] ? (last_err[p][c] == 0xFFFFFFF7u ? "[nowave]" : "[err]") : "");
                fprintf(stderr, "%s\n", line);
                memset(req[p], 0, sizeof req[p]);
                memset(fail[p], 0, sizeof fail[p]);
            }
        }
        if (va == 0x0010C340u) return;
    }
    if (va == 0x0010D990u || va == 0x0010DE60u || va == 0x00191B9Du ||
        va == 0x00191939u || va == 0x00190B14u || va == 0x0010C2A0u) {
        /* GV_SFXLOG=1: the sound manager's effect path (Ghidra: sub_0010D990
         * builds a DSBUFFERDESC at this+8, DirectSoundCreateBuffer
         * 0x191B9D, SetBufferData 0x191939, then Play 0x190B14). An effect
         * that fails either call is dropped silently. */
        static int on = -1;
        static unsigned n;
        if (on < 0) on = getenv("GV_SFXLOG") != NULL;
        if (!on || (++n > 400 && (n & (n - 1)) != 0))
            return;
        if (!is_exit && va == 0x00191B9Du) {
            uint32_t desc = MEM32(esp + 8);
            fprintf(stderr, "[SFX] CreateBuffer ds=%08X desc=%08X {%08X %08X %08X %08X %08X %08X} out=%08X\n",
                    MEM32(esp + 4), desc, MEM32(desc), MEM32(desc + 4), MEM32(desc + 8),
                    MEM32(desc + 12), MEM32(desc + 16), MEM32(desc + 20), MEM32(esp + 12));
            if (MEM32(desc + 12)) {
                uint32_t w = MEM32(desc + 12);
                fprintf(stderr, "[SFX]   wfx tag=%04X ch=%u rate=%u align=%u bits=%u\n",
                        MEM16(w), MEM16(w + 2), MEM32(w + 4), MEM16(w + 12), MEM16(w + 14));
            }
        } else if (!is_exit && va == 0x00191939u) {
            fprintf(stderr, "[SFX] SetBufferData buf=%08X data=%08X bytes=%u first=%08X %08X\n",
                    MEM32(esp + 4), MEM32(esp + 8), MEM32(esp + 12),
                    MEM32(esp + 8) ? MEM32(MEM32(esp + 8)) : 0,
                    MEM32(esp + 8) ? MEM32(MEM32(esp + 8) + 4) : 0);
        } else if (!is_exit && va == 0x00190B14u) {
            fprintf(stderr, "[SFX] Play buf=%08X flags=%08X\n", MEM32(esp + 4), MEM32(esp + 16));
        } else if (!is_exit) {
            fprintf(stderr, "[SFX] enter %06X this=%08X args %08X %08X %08X\n", va, ecx,
                    MEM32(esp + 4), MEM32(esp + 8), MEM32(esp + 12));
        } else {
            fprintf(stderr, "[SFX] exit %06X eax=%08X\n", va, eax);
        }
        return;
    }
    if (!is_exit && (va == 0x00145AB0u || va == 0x00145AD0u)) {
        /* GV_ADXRATE=1: how often CRI's two vblank threads (0x140240 runs
         * server 0x145AB0, which decodes ADX; 0x1402B0 runs 0x145AD0) wake,
         * per second, with the longest gap. Each waits in D3D's
         * BlockUntilVerticalBlank, so this is the vblank rate the guest
         * actually sees. */
        static int on = -1;
        static LARGE_INTEGER freq, last[2], since;
        static unsigned count[2];
        static double worst[2];
        LARGE_INTEGER now;
        int k = va == 0x00145AD0u;
        if (on < 0) {
            on = getenv("GV_ADXRATE") != NULL;
            QueryPerformanceFrequency(&freq);
        }
        if (on) {
            QueryPerformanceCounter(&now);
            if (!since.QuadPart) since = now;
            if (last[k].QuadPart) {
                double gap = (double)(now.QuadPart - last[k].QuadPart) * 1000.0 / freq.QuadPart;
                if (gap > worst[k]) worst[k] = gap;
            }
            last[k] = now;
            count[k]++;
            if (now.QuadPart - since.QuadPart >= freq.QuadPart) {
                fprintf(stderr, "[ADXRATE] adx server %u/s (worst gap %.0f ms), "
                        "second server %u/s (worst %.0f ms)\n",
                        count[0], worst[0], count[1], worst[1]);
                since = now;
                count[0] = count[1] = 0;
                worst[0] = worst[1] = 0;
            }
        }
    }
    static int enabled = -1;
    static unsigned long polls, n;
    if (enabled < 0)
        enabled = getenv("GV_SNDLOG") != NULL;
    if (!enabled)
        return;
    switch (va) {
    case 0x0010BEB0u: case 0x0010CA70u: case 0x0013FE80u: case 0x0013F4E0u:
    case 0x0013FA40u: case 0x0010D3A0u: case 0x0013F810u:
    case 0x0010CDE0u: case 0x0010C8E0u: case 0x00190A99u: case 0x0010BE90u:
    case 0x0013FF60u: case 0x0013FB70u: case 0x0010CFA0u:
    case 0x00145AB0u: case 0x00145AD0u: case 0x00145AF0u: case 0x0013DBECu:
    case 0x0013DC12u: case 0x0013DB00u: case 0x00140240u: case 0x001402B0u:
    case 0x00140320u: case 0x001432A0u: case 0x00142C40u: case 0x0010D170u:
        break;
    case 0x0014AED0u: case 0x001498F0u: case 0x001498B0u:
        if (!is_exit) {
            static unsigned k;
            if (++k < 40 || (k & (k - 1)) == 0)
                fprintf(stderr, "[GVSND] dec %06X #%u caller=%06X args=%08X %08X %08X %08X %08X %08X\n", va, k, MEM32(esp),
                        MEM32(esp + 4), MEM32(esp + 8), MEM32(esp + 12), MEM32(esp + 16), MEM32(esp + 20), MEM32(esp + 24));
        }
        return;
    case 0x00149060u:   /* ADX decode: output = [o+0x64] + [o+0x70]*2, [o+0x68] samples */
        if (!is_exit) {
            uint32_t o = MEM32(esp + 4);
            static unsigned k;
            if (++k < 12 || (k & (k - 1)) == 0)
                fprintf(stderr, "[GVSND] adxdec #%u o=%08X nch=%d buf=%08X len=%d stride6c=%d wpos=%d 60=%d 74=%d 78=%d 54=%d 50=%08X 8=%08X\n", k, o,
                        (int)MEM32(o + 0x58), MEM32(o + 0x64), (int)MEM32(o + 0x68), (int)MEM32(o + 0x6C), (int)MEM32(o + 0x70),
                        (int)MEM32(o + 0x60), (int)MEM32(o + 0x74), (int)MEM32(o + 0x78), (int)MEM32(o + 0x54),
                        MEM32(o + 0x50), MEM32(o + 8));
        }
        return;
    case 0x001424F0u:   /* ADXSTM -> device status via [[obj]+0x2C] */
        if (!is_exit) {
            uint32_t o = MEM32(esp + 4);
            static unsigned k;
            if (o && (++k < 20 || (k & (k - 1)) == 0))
                fprintf(stderr, "[GVSND] devstat #%u obj=%08X fn=%08X dev=%08X busy=%u err=%u\n", k, o,
                        MEM32(MEM32(o) + 0x2C), MEM32(o + 4),
                        MEM32(o + 4) ? MEM32(MEM32(o + 4) + 0x14C) : 0,
                        MEM32(o + 4) ? MEM32(MEM32(o + 4) + 0x148) : 0);
        } else {
            static unsigned k2;
            if (++k2 < 20 || (k2 & (k2 - 1)) == 0)
                fprintf(stderr, "[GVSND] devstat ret #%u eax=%u\n", k2, eax);
        }
        return;
    default:
        if (va < 0x00190080u || va >= 0x00199D00u)   /* DSOUND section */
            return;
    }
    if (va == 0x0013F810u || va == 0x0013FB70u) {
        if (is_exit && (++polls & (polls - 1)) == 0)
            fprintf(stderr, "[GVSND] tid=%lu poll #%lu eax=%u\n",
                    GetCurrentThreadId(), polls, eax);
        return;
    }
    if (is_exit && va == 0x00145AF0u)    /* ADX file server step */
    {
        /* CRI SVM server table: 0x270D38 + id*32, four (fn, arg) slots. */
        static uint32_t last;
        uint32_t sum = 0;
        for (uint32_t k = 0; k < 64; k++)
            sum = sum * 31 + MEM32(0x270D38u + k * 4);
        if (sum != last) {
            last = sum;
            fprintf(stderr, "[GVSND] svm table changed\n");
            for (uint32_t id = 0; id < 8; id++)
                for (uint32_t s = 0; s < 4; s++) {
                    uint32_t at = 0x270D38u + id * 32 + s * 8;
                    if (MEM32(at))
                        fprintf(stderr, "[GVSND] svm id=%u slot=%u fn=%08X arg=%08X\n",
                                id, s, MEM32(at), MEM32(at + 4));
                }
        }
    }
    {
        /* Per-function cap: the effects-image descrambler (sub_00195F45 ->
         * sub_00195F18 -> sub_00195E9F) runs thousands of times. */
        static struct { uint32_t va; unsigned n; } seen[256];
        size_t i;
        for (i = 0; i < 256 && seen[i].va && seen[i].va != va; i++)
            ;
        if (i == 256)
            return;
        seen[i].va = va;
        if (++seen[i].n > 40 || ++n > 20000) {
            /* Past the cap, show the hit count at powers of two so a stalled
             * server stands out from one that keeps running. */
            unsigned k = seen[i].n;
            if (!is_exit && (k & (k - 1)) == 0)
                fprintf(stderr, "[GVSND] tid=%lu %06X hits=%u\n",
                        GetCurrentThreadId(), va, k);
            return;
        }
    }
    if (va == 0x0010CDE0u || va == 0x0010BEB0u || va == 0x001432A0u) {
        /* Wave table (Ghidra sub_0010BEB0): one slot per cue at +0x288,
         * bank-ready id at +0x7E0, bank image at +0x764 (first dword =
         * entry count). An empty slot makes sub_0010C2A0 drop the effect. */
        unsigned filled = 0;
        uint32_t bank = MEM32(0x00F8BDE0u + 0x764);
        for (uint32_t s = 0x288; s < 0x7E0; s += 4)
            filled += MEM32(0x00F8BDE0u + s) != 0;
        fprintf(stderr, "[GVSND] bufs %s %06X ptinfo0=%08X ptinfo1=%08X bank=%08X dev81E60buf=%08X/%08X dev81FB0buf=%08X/%08X "
                "wavetable=%u filled ready=%08X entries=%u eax=%08X\n",
                is_exit ? "exit" : "enter", va, MEM32(0x00F8BDE0u + 0x60), MEM32(0x00F8BDE0u + 0x64),
                bank, MEM32(0x281E60u + 4), MEM32(0x281E60u + 0x144),
                MEM32(0x281FB0u + 4), MEM32(0x281FB0u + 0x144),
                filled, MEM32(0x00F8BDE0u + 0x7E0), bank ? MEM32(bank) : 0, eax);
        if (is_exit && va == 0x0010BEB0u && bank) {
            /* The bank image as read, to compare with SOUNDWAV.BIN. */
            char name[64];
            FILE *f;
            snprintf(name, sizeof name, "gv_bank_%X.bin", MEM32(0x00F8BDE0u + 0x7E0));
            if ((f = fopen(name, "wb")) != NULL) {
                for (uint32_t o = 0; o < 0x40000; o += 4) {
                    uint32_t w = MEM32(bank + o);
                    fwrite(&w, 4, 1, f);
                }
                fclose(f);
            }
        }
    }
    if (!is_exit && va == 0x0010C8E0u)
        fprintf(stderr, "[GVSND] effects setup obj=%08X dsound=%08X\n", ecx, MEM32(ecx + 0x17C));
    if (va == 0x00191D57u)   /* DirectSoundCreate(guid, &ds, outer) */
        fprintf(stderr, "[GVSND] DirectSoundCreate %s ppds=%08X eax=%08X\n", is_exit ? "exit" : "enter",
                is_exit ? 0 : MEM32(esp + 8), eax);
    if (!is_exit && va == 0x001924C9u)   /* DSP image loader: mailbox at base+0x810 */
        fprintf(stderr, "[GVSND] dsp loader base=%08X\n",
                MEM32(MEM32(MEM32(ecx + 8) + 0x10)));
    if (!is_exit)
        fprintf(stderr, "[GVSND] tid=%lu enter %06X caller=%06X a1=%08X a2=%08X ecx=%08X\n",
                GetCurrentThreadId(), va, MEM32(esp), MEM32(esp + 4), MEM32(esp + 8), ecx);
    else
        fprintf(stderr, "[GVSND] tid=%lu exit %06X eax=%08X\n",
                GetCurrentThreadId(), va, eax);
    fflush(stderr);
}

/* GV_CAMLOG=1: camera position (inverse of the view translation in the
 * matrix that sub_0002EEF0 culls the stage with) for the first 900 stage
 * frames after the stage builder sub_00033530 runs. On xemu stage 1's first
 * frame is cam=(-347.739,175.922,2043.998). Needs 0x00033530 and 0x0002EEF0
 * in config/trace-functions.json. */
static void gv_camlog(uint32_t va)
{
    static int enabled = -1, built;
    static unsigned frame;
    if (enabled < 0)
        enabled = getenv("GV_CAMLOG") != NULL;
    if (!enabled)
        return;
    if (va == 0x00033530u) {
        built = 1;
        frame = 0;
        fprintf(stderr, "[GVCAM] stage build\n");
        return;
    }
    /* Camera target (the player) once per frame: sub_00042A60's two vector
     * arguments, to compare with the same capture from xemu. */
    if (va == 0x00042A60u && built && frame < 900) {
        static unsigned last = ~0u;
        if (last != frame) {
            uint32_t a = MEM32(esp + 4), b = MEM32(esp + 8);
            last = frame;
            /* Snapshots for a byte diff against xemu (gdb_tgtsnap.py): the
             * 4 KB around the player position, and the static image. */
            if (frame == 50 || frame == 56 || frame == 57 || frame == 58 ||
                frame == 60 || frame == 70) {
                char name[64];
                FILE *f;
                snprintf(name, sizeof(name), "gv_obj_f%u.bin", frame);
                if ((f = fopen(name, "wb"))) {
                    fwrite((void *)(uintptr_t)(a - 0x800 + g_xbox_mem_offset), 1, 0x1000, f);
                    fclose(f);
                }
                snprintf(name, sizeof(name), "gv_img_f%u.bin", frame);
                if ((f = fopen(name, "wb"))) {
                    fwrite((void *)(uintptr_t)(0x10000 + g_xbox_mem_offset), 1, 0x2F0000, f);
                    fclose(f);
                }
                fprintf(stderr, "[GVCAM] f=%u snap a=0x%08X\n", frame, a);
            }
            fprintf(stderr, "[GVCAM] f=%u tgt a=(%.3f,%.3f,%.3f) b=(%.3f,%.3f,%.3f)\n",
                    frame, MEMF(a), MEMF(a + 4), MEMF(a + 8),
                    MEMF(b), MEMF(b + 4), MEMF(b + 8));
        }
        return;
    }
    if (va != 0x0002EEF0u || !built || frame >= 900)
        return;
    uint32_t m = MEM32(MEM32(0x00270F2Cu));
    float t[3] = { MEMF(m + 0x30), MEMF(m + 0x34), MEMF(m + 0x38) };
    float c[3];
    for (int k = 0; k < 3; k++)
        c[k] = -(MEMF(m + k * 16) * t[0] + MEMF(m + k * 16 + 4) * t[1] +
                 MEMF(m + k * 16 + 8) * t[2]);
    fprintf(stderr, "[GVCAM] f=%u cam=(%.3f,%.3f,%.3f) t=(%.3f,%.3f,%.3f)\n",
            frame++, c[0], c[1], c[2], t[0], t[1], t[2]);
}

static void gv_fencelog(uint32_t va, int is_exit);

void gv_sensor_gq(uint32_t va, int is_exit);   /* mods/gv_sensor.c */
void gv_title_decide(void);                    /* mods/gv_title.c */

/* GV_DRAWLOG=1: which game code draws what. The XDK draw entry points (the
 * D3D-section functions that write SET_BEGIN_END: sub_0019EB30, 0019F180,
 * 0019F2E0, 0019F420, 0019F4C0, 0019F7C0, 0019F800; all in
 * config/trace-functions.json) are traced, grouped by entry point, the
 * primitive type (first argument) and the caller chain (the first 4 .text
 * addresses on the guest stack). A new group is logged once as [DRAWLOG];
 * every 10 s each group's calls and summed second argument (the vertex or
 * index count of sub_0019F4C0) over that time. */
static void gv_drawlog(uint32_t va)
{
    static int on = -1;
    static struct { uint32_t va, prim, chain[4]; uint64_t n, last, sum, sumlast; uint32_t lo, hi; } k[512];
    static int nk;
    static uint64_t next_report;
    uint32_t chain[4], prim, cnt;
    int c = 0, i;
    if (on < 0)
        on = getenv("GV_DRAWLOG") != NULL;
    if (!on || ((va & 0xFFFFF000u) != 0x0019E000u && (va & 0xFFFFF000u) != 0x0019F000u))
        return;
    for (i = 0; i < 64 && c < 4; i++) {
        uint32_t v = MEM32(esp + 4 * i);
        if (v >= 0x00011000u && v < 0x0018FA20u)
            chain[c++] = v;
    }
    for (; c < 4; c++)
        chain[c] = 0;
    prim = MEM32(esp + 4);
    cnt = MEM32(esp + 8);
    for (i = 0; i < nk; i++)
        if (k[i].va == va && k[i].prim == prim && !memcmp(k[i].chain, chain, sizeof(chain)))
            break;
    if (i == nk && nk < 512) {
        memset(&k[nk], 0, sizeof(k[nk]));
        k[nk].va = va;
        k[nk].prim = prim;
        memcpy(k[nk].chain, chain, sizeof(chain));
        k[nk].lo = 0xFFFFFFFFu;
        {
            SYSTEMTIME lt;
            GetLocalTime(&lt);
            fprintf(stderr, "[DRAWLOG] new #%d %02u:%02u:%02u.%03u sub_%08X prim %u chain %06X %06X %06X %06X (first count %u)\n",
                    nk, lt.wHour, lt.wMinute, lt.wSecond, lt.wMilliseconds, va, prim,
                    chain[0], chain[1], chain[2], chain[3], cnt);
        }
        nk++;
    }
    if (i < nk) {
        k[i].n++;
        k[i].sum += cnt;
        if (cnt < k[i].lo) k[i].lo = cnt;
        if (cnt > k[i].hi) k[i].hi = cnt;
    }
    {
        uint64_t now = GetTickCount64();
        if (now >= next_report) {
            if (next_report) {
                {
                    SYSTEMTIME lt;
                    GetLocalTime(&lt);
                    fprintf(stderr, "[DRAWLOG] %02u:%02u:%02u.%03u:", lt.wHour, lt.wMinute, lt.wSecond, lt.wMilliseconds);
                }
                for (int j = 0; j < nk; j++)
                    if (k[j].n != k[j].last)
                        fprintf(stderr, " #%d=%llux/%llu(%u..%u)", j,
                                (unsigned long long)(k[j].n - k[j].last),
                                (unsigned long long)(k[j].sum - k[j].sumlast), k[j].lo, k[j].hi);
                fprintf(stderr, "\n");
                for (int j = 0; j < nk; j++) {
                    k[j].last = k[j].n;
                    k[j].sumlast = k[j].sum;
                    k[j].lo = 0xFFFFFFFFu;
                    k[j].hi = 0;
                }
            }
            next_report = now + (getenv("GV_DRAWLOG")[0] == '2' ? 250 : 10000);
        }
    }
}

/* GV_PIECELOG=1: the model piece dispatcher sub_00129F70(this=ecx: model,
 * piece index, flags) and the per-piece draw functions it chooses between.
 * Each new combination is logged once as [PIECE] (up to 400): the model, the
 * piece index, the flags argument, the model's +0x1C bit 0 and +0x38, and the
 * piece descriptor's (model +0x0C + index * 128) +0x74 and +0x78; every 10 s
 * how often each draw function was entered. */
static void gv_piecelog(uint32_t va)
{
    static int on = -1;
    static struct { uint32_t model, idx, flags, m1c, m38, d74, d78; } k[400];
    static int nk;
    static const uint32_t fns[] = { 0x00129650, 0x001296C0, 0x00129BA0, 0x00129740, 0x00129830,
                                    0x001298B0, 0x001297B0, 0x00129930, 0x001226D0, 0x00129F70 };
    static uint64_t cnt[10], next_report;
    if (on < 0)
        on = getenv("GV_PIECELOG") != NULL;
    if (!on)
        return;
    for (int i = 0; i < 10; i++)
        if (va == fns[i])
            cnt[i]++;
    if (va == 0x00129F70u) {
        uint32_t m = ecx, idx = MEM32(esp + 4), fl = MEM32(esp + 8);
        uint32_t d = MEM32(m + 0x0C) + idx * 128;
        uint32_t m1c = MEM32(m + 0x1C) & 1, m38 = MEM32(m + 0x38);
        uint32_t d74 = idx ? MEM32(d + 0x74) : 0, d78 = idx ? MEM32(d + 0x78) : 0;
        int i;
        for (i = 0; i < nk; i++)
            if (k[i].model == m && k[i].idx == idx && k[i].flags == fl && k[i].m1c == m1c &&
                    k[i].m38 == m38 && k[i].d74 == d74 && k[i].d78 == d78)
                break;
        if (i == nk && nk < 400) {
            k[nk].model = m; k[nk].idx = idx; k[nk].flags = fl; k[nk].m1c = m1c;
            k[nk].m38 = m38; k[nk].d74 = d74; k[nk].d78 = d78;
            fprintf(stderr, "[PIECE] new #%d model %08X piece %u flags %08X m1C&1=%u m38=%08X d74=%u d78=%u ret %06X\n",
                    nk, m, idx, fl, m1c, m38, d74, d78, MEM32(esp));
            if (d78 == 2) {
                /* The skinned piece: the object at model +8 gets vtable +0x50
                 * (d, model +0x44, model +0x10 + 1) before the draw. */
                uint32_t obj = MEM32(m + 8), vt = MEM32(obj), dev = MEM32(0x233D10);
                fprintf(stderr, "[PIECE]   skinned: obj %08X vtable %08X +40=%08X +50=%08X +58=%08X; "
                        "args d0=%08X m44=%08X m10=%08X; device vtable %08X +48=%08X\n",
                        obj, vt, MEM32(vt + 0x40), MEM32(vt + 0x50), MEM32(vt + 0x58),
                        MEM32(d), MEM32(m + 0x44), MEM32(m + 0x10), MEM32(dev), MEM32(MEM32(dev) + 0x48));
            }
            nk++;
        }
    }
    {
        uint64_t now = GetTickCount64();
        if (now >= next_report) {
            if (next_report) {
                fprintf(stderr, "[PIECE] 10 s:");
                for (int i = 0; i < 10; i++)
                    fprintf(stderr, " %06X=%llu", fns[i], (unsigned long long)cnt[i]);
                fprintf(stderr, "\n");
                memset(cnt, 0, sizeof(cnt));
            }
            next_report = now + 10000;
        }
    }
}

/* GV_PIECESHOT=1: which pieces of each model the dispatcher sub_00129F70 is
 * asked to draw, per 200 ms window. A model's line is logged when its piece
 * set or the per-piece state changes: piece index, flags argument, model
 * +0x1C bit 0, +0x24, +0x38, descriptor +0x74/+0x78, and the dispatcher's
 * cached device state at 0x2650E4/0x2650E0/0x2650DC on entry. For the intro
 * cutscene where Kelly's outfit pieces go missing in the first shot. */
static void gv_pieceshot(uint32_t va)
{
    static int on = -1;
    enum { MODELS = 48, PIECES = 64 };
    static struct {
        uint32_t model, n, sig, last_sig, last_n;
        uint32_t piece[PIECES], st[PIECES];
    } m[MODELS];
    static int nm;
    static uint64_t window_end;
    uint64_t now;
    if (on < 0)
        on = getenv("GV_PIECESHOT") != NULL;
    if (!on)
        return;
    now = GetTickCount64();
    if (now >= window_end) {
        for (int i = 0; i < nm; i++) {
            if (m[i].n && (m[i].sig != m[i].last_sig || m[i].n != m[i].last_n)) {
                char line[2048];
                int len = snprintf(line, sizeof(line), "[PSHOT] %llu model %08X %u pieces:",
                                   (unsigned long long)now, m[i].model, m[i].n);
                for (uint32_t j = 0; j < m[i].n && len < (int)sizeof(line) - 24; j++)
                    len += snprintf(line + len, sizeof(line) - len, " %u/%X", m[i].piece[j], m[i].st[j]);
                fprintf(stderr, "%s\n", line);
            }
            if (m[i].n) {
                m[i].last_sig = m[i].sig;
                m[i].last_n = m[i].n;
            }
            m[i].n = 0;
            m[i].sig = 0;
        }
        window_end = now + 200;
    }
    if (va != 0x00129F70u && va != 0x00129930u && va != 0x001226D0u)
        return;
    {
        /* 0x129F70: (piece index, flags). 0x129930 / 0x1226D0 (the per-piece
         * draws the model loops at 0x123160 / 0x122EF7 / 0x12A1AB call): the
         * 128-byte piece descriptor; its index is from model +0x0C. */
        uint32_t model = ecx, arg = MEM32(esp + 4), fl = 0, idx, d;
        if (va == 0x00129F70u) {
            idx = arg;
            fl = MEM32(esp + 8);
            d = MEM32(model + 0x0C) + idx * 128;
        } else {
            d = arg;
            idx = (d - MEM32(model + 0x0C)) / 128u;
            if (idx > 999) idx = 999;
        }
        uint32_t ret = MEM32(esp) & 0xFFF;
        uint32_t st = (fl & 0xF) | ((MEM32(model + 0x1C) & 1) << 4) |
                      ((va == 0x001226D0u) << 5) |
                      ((MEM32(model + 0x38) == 0xFFFFFFFFu) << 9) |
                      ((MEM32(d + 0x78) & 0xF) << 10) |
                      ((MEM32(d + 0x74) & 0xF) << 14) |
                      ((MEM32(0x2650E4) & 1) << 18) | ((MEM32(0x2650E0) & 0xF) << 19) |
                      ((MEM32(0x2650DC) & 1) << 23) | (ret << 24 & 0xFF000000u);
        int i;
        for (i = 0; i < nm; i++)
            if (m[i].model == model) break;
        if (i == nm) {
            if (nm == MODELS) {
                i = 0;   /* reuse the first slot; models come and go per shot */
                memset(&m[0], 0, sizeof(m[0]));
            } else {
                nm++;
            }
            m[i].model = model;
        }
        for (uint32_t j = 0; j < m[i].n; j++)
            if (m[i].piece[j] == idx && m[i].st[j] == st)
                return;   /* each distinct piece once per window */
        if (m[i].n < PIECES) {
            m[i].piece[m[i].n] = idx;
            m[i].st[m[i].n] = st;
            m[i].n++;
            m[i].sig += (idx * 2654435761u) ^ (st * 40503u);
        }
    }
}

/* GV_SKINLOG=1: the skinned piece draw sub_00129BA0(this=ecx model, d =
 * 128-byte piece descriptor). It loops d+0x74 times over 32-byte records at
 * d+0x70 and draws each through the model +8 object's vtable +0x58 with
 * (d+0, rec+0, rec+4). Each new (model, descriptor) is logged once with its
 * records, and the model's +0x0C piece table position, with wall time. */
static void gv_skinlog(uint32_t va)
{
    static int on = -1;
    static uint32_t seen[256][2];
    static int nseen;
    if (on < 0)
        on = getenv("GV_SKINLOG") != NULL;
    if (!on || va != 0x00129BA0u)
        return;
    {
        uint32_t model = ecx, d = MEM32(esp + 4), n = MEM32(d + 0x74), recs = MEM32(d + 0x70);
        char line[1024];
        int len;
        SYSTEMTIME lt;
        for (int i = 0; i < nseen; i++)
            if (seen[i][0] == model && seen[i][1] == d)
                return;
        if (nseen < 256) {
            seen[nseen][0] = model;
            seen[nseen++][1] = d;
        }
        GetLocalTime(&lt);
        len = snprintf(line, sizeof(line),
                       "[SKIN] %02u:%02u:%02u.%03u model %08X (+0C %08X +08 %08X +44 %08X) piece %08X idx %d d0 %08X d74 %u d78 %u recs %08X:",
                       lt.wHour, lt.wMinute, lt.wSecond, lt.wMilliseconds, model, MEM32(model + 0x0C),
                       MEM32(model + 0x08), MEM32(model + 0x44), d,
                       (int)((d - MEM32(model + 0x0C)) / 128u), MEM32(d), n, MEM32(d + 0x78), recs);
        for (uint32_t r = 0; r < n && r < 8 && len < (int)sizeof(line) - 64; r++) {
            uint32_t q = recs + r * 32;
            len += snprintf(line + len, sizeof(line) - len, " [%u %u %08X %08X %08X]",
                            MEM32(q), MEM32(q + 4), MEM32(q + 8), MEM32(q + 12), MEM32(q + 16));
        }
        fprintf(stderr, "%s\n", line);
    }
}

void recomp_trace_enter(const char *name, uint32_t va)
{
    gv_skinlog(va);
    gv_pieceshot(va);
    if (va == 0x00136860u)
        gv_title_decide();
    gv_sensor_gq(va, 0);
    gv_drawlog(va);
    gv_piecelog(va);
    gv_fencelog(va, 0);
    gv_draw_chain(va);
    gv_colllog(va, 0);
    gv_sndlog(va, 0);
    gv_camlog(va);
    gv_mods_trace(va, 0);
    gv_check_list_slot(va);
    gv_trace_event("enter", name, va);
}

void recomp_trace_exit(const char *name, uint32_t va)
{
    gv_sensor_gq(va, 1);
    gv_fencelog(va, 1);
    gv_colllog(va, 1);
    gv_sndlog(va, 1);
    gv_mods_trace(va, 1);
    gv_trace_event("exit", name, va);
}

void recomp_trace_esp(const char *name, const char *tag)
{
    static struct { const char *name; const char *tag; uint64_t count; } slots[128];
    if (!gv_trace_enabled())
        return;
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); ++i) {
        if (slots[i].name == NULL ||
            (strcmp(slots[i].name, name) == 0 && strcmp(slots[i].tag, tag) == 0)) {
            slots[i].name = name;
            slots[i].tag = tag;
            uint64_t count = ++slots[i].count;
            if (count <= 12 || (count & (count - 1)) == 0)
                fprintf(stderr, "[GVTRACE] tail %s %s n=%llu esp=0x%08X eax=0x%08X\n",
                        name, tag, (unsigned long long)count, esp, eax);
            return;
        }
    }
}

void recomp_unresolved_stub(uint32_t va)
{
    gv_trace_event("unlifted", "unresolved-entry", va);
}

/*
 * The XBE's 0x00174A90 is the MSVC memmove routine. It takes
 * (destination, source, byte_count) on the guest stack and returns the
 * destination in EAX. Its backwards-copy path jumps through a table indexed
 * with a negated ECX. The current translator scans that table only forward,
 * misdecodes the embedded table bytes as instructions, and dispatches the
 * reached case 0x00174D2C as a missing function. Override the enclosing
 * routine rather than adding that internal label as a function seed.
 * The call already pushed a guest return VA; RET consumes its four bytes.
 */
void sub_00174A90(void)
{
    uint32_t destination = MEM32(esp + 4);
    uint32_t source = MEM32(esp + 8);
    uint32_t byte_count = MEM32(esp + 12);
    if (byte_count != 0)
        memmove((void *)XBOX_PTR(destination),
                (const void *)XBOX_PTR(source), byte_count);
    eax = destination;
    esp += 4;
}

/* ── Controller input: the XDK XInput API, on the host controller ───────
 *
 * XInput on the Xbox is XDK library code in the XPP section that drives the
 * USB host controller, which the runtime does not emulate, so no pad was ever
 * reported and START did nothing. These replace the eight entry points Gun
 * Valkyrie's DirectInput-style pad layer (sub_00169690 enumerate,
 * sub_001699C0 open, sub_00169E80 per-frame read) calls with xboxrecomp's
 * src/input: a real controller through XInput, or on port 0 the keyboard
 * stand-in or an XBOXRECOMP_PAD_SCRIPT. Addresses and stdcall argument sizes
 * (each original's `ret`) were read from the retail XBE. Same approach as
 * Breakdown's overrides, but this title's XDK differs:
 *   - the pad layer opens with fAutoPoll clear and calls XInputPoll itself;
 *   - it enumerates with XGetDevices as well as XGetDeviceChanges;
 *   - XINPUT_CAPABILITIES is packed: SubType +0, Reserved +1, In (gamepad)
 *     +3, Out (rumble) +21, 25 bytes (the original zeroes 6 dwords + 1 byte
 *     and reads the In/Out reports to +1/+0x13 behind a 2-byte header).
 * XGetDeviceChanges is also called for memory units (type 0x001AD4B0); they
 * report nothing, so XMountMU is never reached.
 * XINPUT_STATE: DWORD dwPacketNumber; gamepad at +4. XINPUT_FEEDBACK: DWORD
 * dwStatus; HANDLE hEvent; rumble at +66. */

#define GV_XDEVICE_TYPE_GAMEPAD  0x001AD440u   /* XPP device-type table */
#define GV_PAD_HANDLE_BASE       0x58490000u   /* handle = base + port; only
                                                * these overrides look inside */
#define GV_ERROR_INVALID_HANDLE        6u
#define GV_ERROR_DEVICE_NOT_CONNECTED  0x48Fu
#define GV_ERROR_IO_PENDING            0x3E5u

/* Ports already reported to the title, shared by XGetDevices and
 * XGetDeviceChanges as the XPP table's "last reported" word is. Pads attached
 * at boot are not changes: the title reads them with XGetDevices, and
 * sub_00169690 fails its enumeration whenever XGetDeviceChanges reports one. */
static uint32_t gv_pads_reported;
static int gv_pads_seeded;

static void gv_pads_seed(void)
{
    if (!gv_pads_seeded) {
        gv_pads_seeded = 1;
        gv_pads_reported = (uint32_t)xbox_InputConnectedMask() & 0xF;
    }
}

static int gv_pad_port(uint32_t handle)
{
    uint32_t port = handle - GV_PAD_HANDLE_BASE;
    return port < XBOX_MAX_CONTROLLERS ? (int)port : -1;
}

static int gv_pad_connected(int port)
{
    return (xbox_InputConnectedMask() >> port) & 1;
}

/* DWORD XGetDevices(PXPP_DEVICE_TYPE) -- ret 4 */
void sub_001AE23D(void)
{
    uint32_t type = MEM32(esp + 4);

    eax = 0;
    if (type == GV_XDEVICE_TYPE_GAMEPAD) {
        gv_pads_seeded = 1;
        eax = (uint32_t)xbox_InputConnectedMask() & 0xF;
        gv_pads_reported = eax;
    }
    esp += 4 + 4;
}

/* BOOL XGetDeviceChanges(PXPP_DEVICE_TYPE, PDWORD pdwInsertions,
 *                        PDWORD pdwRemovals) -- ret 0xC */
void sub_001AE25F(void)
{
    uint32_t type = MEM32(esp + 4), p_ins = MEM32(esp + 8), p_rem = MEM32(esp + 12);
    uint32_t ins = 0, rem = 0;

    if (type == GV_XDEVICE_TYPE_GAMEPAD) {
        uint32_t now;
        gv_pads_seed();
        now = (uint32_t)xbox_InputConnectedMask() & 0xF;
        ins = now & ~gv_pads_reported;
        rem = gv_pads_reported & ~now;
        gv_pads_reported = now;
        if (ins | rem)
            fprintf(stderr, "[INPUT] XGetDeviceChanges: gamepad ports inserted 0x%X "
                    "removed 0x%X\n", ins, rem);
    }
    MEM32(p_ins) = ins;
    MEM32(p_rem) = rem;
    eax = (ins | rem) != 0;
    esp += 4 + 12;
}

/* HANDLE XInputOpen(PXPP_DEVICE_TYPE, DWORD dwPort, DWORD dwSlot,
 *                   PXINPUT_POLLING_PARAMETERS) -- ret 0x10 */
void sub_001B47DF(void)
{
    uint32_t type = MEM32(esp + 4), port = MEM32(esp + 8), slot = MEM32(esp + 12);

    eax = 0;   /* NULL: no device there */
    if (type == GV_XDEVICE_TYPE_GAMEPAD && port < XBOX_MAX_CONTROLLERS
            && slot == 0 /* XDEVICE_NO_SLOT */ && gv_pad_connected((int)port))
        eax = GV_PAD_HANDLE_BASE + port;
    fprintf(stderr, "[INPUT] XInputOpen(port %u) -> 0x%08X\n", port, eax);
    esp += 4 + 16;
}

/* VOID XInputClose(HANDLE) -- ret 4 */
void sub_001B4854(void)
{
    esp += 4 + 4;
}

/* DWORD XInputGetCapabilities(HANDLE, PXINPUT_CAPABILITIES) -- ret 8 */
void sub_001B4860(void)
{
    uint32_t handle = MEM32(esp + 4), p = MEM32(esp + 8), i;
    int port = gv_pad_port(handle);

    if (port < 0 || !gv_pad_connected(port)) {
        eax = GV_ERROR_DEVICE_NOT_CONNECTED;
    } else {
        for (i = 0; i < 25; i++)
            MEM8(p + i) = 0;
        MEM8(p) = 1;                       /* XINPUT_DEVSUBTYPE_GC_GAMEPAD */
        MEM16(p + 3) = 0x00FF;             /* all eight digital buttons */
        for (i = 0; i < 8; i++)
            MEM8(p + 5 + i) = 0xFF;        /* 8-bit analog buttons */
        for (i = 0; i < 4; i++)
            MEM16(p + 13 + 2 * i) = 0xFFFF;  /* full-resolution sticks */
        MEM16(p + 21) = 0xFFFF;            /* both rumble motors */
        MEM16(p + 23) = 0xFFFF;
        eax = 0;
    }
    esp += 4 + 8;
}

/* DWORD XInputGetState(HANDLE, PXINPUT_STATE) -- ret 8 */
void sub_001B4A52(void)
{
    uint32_t handle = MEM32(esp + 4), p = MEM32(esp + 8), i;
    int port = gv_pad_port(handle);
    XBOX_INPUT_STATE state;

    if (port < 0) {
        eax = GV_ERROR_INVALID_HANDLE;
    } else if (xbox_InputGetState((DWORD)port, &state) != 0) {
        eax = GV_ERROR_DEVICE_NOT_CONNECTED;
    } else {
        /* GV_NO_PAD=1: the pad stays connected (no "controller removed"
         * pause) but reads idle, so unattended runs ignore a pad that is in
         * use elsewhere. */
        static int no_pad = -1;
        if (no_pad < 0) no_pad = getenv("GV_NO_PAD") != NULL;
        if (no_pad) memset(&state.Gamepad, 0, sizeof(state.Gamepad));
        if (port == 0)
            gv_mods_pad(&state.Gamepad.wButtons, state.Gamepad.bAnalogButtons,
                        &state.Gamepad.sThumbLX, &state.Gamepad.sThumbLY);
        if (port == 0)
            gv_task_probe();
        if (port == 0)
            gv_padfile_sticks(&state.Gamepad.sThumbLX, &state.Gamepad.sThumbLY,
                              &state.Gamepad.sThumbRX, &state.Gamepad.sThumbRY);
        /* The packet number changes exactly when what the title sees does:
         * a remapped pad (Bumper Flips) changes while the host pad's own
         * packet number stays put, e.g. a held bumper playing a flip. */
        {
            static XBOX_GAMEPAD seen[XBOX_MAX_CONTROLLERS];
            static uint32_t packet[XBOX_MAX_CONTROLLERS];
            if (packet[port] == 0 || memcmp(&state.Gamepad, &seen[port], sizeof(XBOX_GAMEPAD)) != 0) {
                seen[port] = state.Gamepad;
                packet[port]++;
            }
            MEM32(p) = packet[port];
        }
        MEM16(p + 4) = state.Gamepad.wButtons;
        for (i = 0; i < 8; i++)
            MEM8(p + 6 + i) = state.Gamepad.bAnalogButtons[i];
        MEM16(p + 14) = (uint16_t)state.Gamepad.sThumbLX;
        MEM16(p + 16) = (uint16_t)state.Gamepad.sThumbLY;
        MEM16(p + 18) = (uint16_t)state.Gamepad.sThumbRX;
        MEM16(p + 20) = (uint16_t)state.Gamepad.sThumbRY;
        eax = 0;
    }
    esp += 4 + 8;
}

/* DWORD XInputSetState(HANDLE, PXINPUT_FEEDBACK) -- ret 8
 *
 * Asynchronous on the console. The motors are set at once here, so
 * Header.dwStatus reads done straight away; sub_00169E80 sends the next
 * request only once it no longer reads ERROR_IO_PENDING. */
void sub_001B4AC3(void)
{
    uint32_t handle = MEM32(esp + 4), p = MEM32(esp + 8);
    int port = gv_pad_port(handle);

    if (port < 0) {
        eax = GV_ERROR_INVALID_HANDLE;
    } else {
        XBOX_VIBRATION vibration;
        vibration.wLeftMotorSpeed = MEM16(p + 66);
        vibration.wRightMotorSpeed = MEM16(p + 68);
        xbox_InputSetState((DWORD)port, &vibration);   /* no-op without a pad */
        MEM32(p) = 0;                      /* Header.dwStatus = ERROR_SUCCESS */
        eax = GV_ERROR_IO_PENDING;
    }
    esp += 4 + 8;
}

/* DWORD XInputPoll(HANDLE) -- ret 4. XInputGetState reads the host pad
 * directly, so there is nothing to request. */
void sub_001B4AFB(void)
{
    int port = gv_pad_port(MEM32(esp + 4));

    eax = (port >= 0 && gv_pad_connected(port)) ? 0 : GV_ERROR_DEVICE_NOT_CONNECTED;
    esp += 4 + 4;
}

/* CRI's idle thread: counts loop passes into 0x27069C until 0x2706B4 is set,
 * then exits. On the console it runs at idle priority on the one CPU; here it
 * is a host thread spinning a whole core (100% of its samples, GV_PROF). The
 * counter is never read, so the loop sleeps between passes. */
void sub_00140200(void)
{
    while (MEM32(0x2706B4) == 0) {
        MEM32(0x27069C) = MEM32(0x27069C) + 1;
        Sleep(1);
    }
    PUSH32(esp, 0xF0000001u);
    MEM32(0x2706B8) = 1;
    PUSH32(esp, 0x00140238u);
    sub_0013DCA1();
}

/* GV_FENCELOG=1: where XDK D3D waits for the GPU. sub_0019DEA0 waits for
 * the push buffer to pass a fence (spinning on the GET copy, or blocking on
 * device+0x2440 when it is far behind); sub_0019DF90 makes space in the
 * push buffer and waits there when it wraps; D3D calls reach it through
 * sub_0019E110. Each wait is keyed by its caller, and for waits on the
 * make-space path also by the D3D call that asked for space. Every 5 s:
 * per key, the wait count and total ms. Needs 0x0019DEA0 and 0x0019E110 in
 * config/trace-functions.json (called directly, so a sub_X_gen wrap would
 * not see them). */
static struct { uint32_t key, sub; unsigned n; double ms; } g_fence[64];
static CRITICAL_SECTION g_fence_cs;
static INIT_ONCE g_fence_once = INIT_ONCE_STATIC_INIT;
static int g_fencelog;

static BOOL CALLBACK fencelog_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSection(&g_fence_cs);
    g_fencelog = getenv("GV_FENCELOG") != NULL;
    return TRUE;
}

static void fencelog_add(uint32_t key, uint32_t sub, double ms)
{
    static LARGE_INTEGER freq, last;
    LARGE_INTEGER now;
    int i;
    EnterCriticalSection(&g_fence_cs);
    for (i = 0; i < 64 && g_fence[i].n && (g_fence[i].key != key || g_fence[i].sub != sub); i++) {}
    if (i < 64) {
        g_fence[i].key = key; g_fence[i].sub = sub;
        g_fence[i].n++; g_fence[i].ms += ms;
    }
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&last); }
    QueryPerformanceCounter(&now);
    if (now.QuadPart - last.QuadPart > 5 * freq.QuadPart) {
        double total = 0;
        for (i = 0; i < 64 && g_fence[i].n; i++) total += g_fence[i].ms;
        fprintf(stderr, "[FENCE] %.0f ms waiting in 5 s:", total);
        for (i = 0; i < 64 && g_fence[i].n; i++)
            if (g_fence[i].ms >= 5.0)
                fprintf(stderr, " %06X/%08X:%u=%.0fms", g_fence[i].key, g_fence[i].sub,
                        g_fence[i].n, g_fence[i].ms);
        fprintf(stderr, "\n");
        memset(g_fence, 0, sizeof(g_fence));
        last = now;
    }
    LeaveCriticalSection(&g_fence_cs);
}

static void gv_fencelog(uint32_t va, int is_exit)
{
    static __thread uint32_t t_space_caller, t_ret, t_sub;
    static __thread LARGE_INTEGER t_start;
    static __thread uint32_t t_lock_caller;
    if (va != 0x0019DEA0u && va != 0x0019E110u && va != 0x00156710u)
        return;
    InitOnceExecuteOnce(&g_fence_once, fencelog_init, NULL, NULL);
    if (!g_fencelog)
        return;
    /* sub_00156710: IDirect3DVertexBuffer8::Lock(this, offset, size,
     * ppData, flags) thunk (Ghidra: this, ppData, flags) to sub_001A0AF0, which blocks in sub_0019E210
     * (BlockOnResource) unless flags has 0x20/0x80. Waits there are keyed
     * by the game's caller, with the lock flags in the top byte. */
    if (va == 0x00156710u && !is_exit && getenv("GV_LOCKLOG")) {
        /* Which vertex buffers the game locks: this (+4 = D3D resource),
         * its Common word (0x780000 = internal refs: still bound) and its
         * last-use fence (+8). Distinct buffers per 5 s. */
        static struct { uint32_t vb; unsigned n, bound; } v[256];
        static ULONGLONG since;
        uint32_t vb = MEM32(MEM32(esp + 4) + 4);
        int i;
        for (i = 0; i < 256 && v[i].n && v[i].vb != vb; i++) {}
        if (i < 256) { v[i].vb = vb; v[i].n++; v[i].bound += (MEM32(vb) & 0x780000u) != 0; }
        if (!since) since = GetTickCount64();
        if (GetTickCount64() - since > 5000) {
            int k = 0; unsigned tot = 0;
            for (i = 0; i < 256 && v[i].n; i++) { k++; tot += v[i].n; }
            fprintf(stderr, "[LOCKLOG] %u locks on %d buffers:", tot, k);
            for (i = 0; i < 256 && v[i].n && i < 12; i++)
                fprintf(stderr, " %08X:%u/%u", v[i].vb, v[i].n, v[i].bound);
            fprintf(stderr, "\n");
            memset(v, 0, sizeof(v)); since = GetTickCount64();
        }
    }
    if (va == 0x00156710u) {
        t_lock_caller = is_exit ? 0 : ((MEM32(esp) & 0xFFFFFFu) | (MEM32(esp + 12) << 24));
        return;
    }
    if (va == 0x0019E110u) {
        t_space_caller = is_exit ? 0 : MEM32(esp);
        return;
    }
    if (!is_exit) {
        t_ret = MEM32(esp);
        /* Returns into sub_0019DF90 (0x19DF90-0x19E0FF): the make-space path. */
        t_sub = (t_ret >= 0x0019DF90u && t_ret < 0x0019E100u) ? t_space_caller :
                (t_ret >= 0x0019E210u && t_ret < 0x0019E250u) ? t_lock_caller : 0;
        QueryPerformanceCounter(&t_start);
    } else {
        LARGE_INTEGER b, f;
        QueryPerformanceCounter(&b);
        QueryPerformanceFrequency(&f);
        fencelog_add(t_ret, t_sub, (double)(b.QuadPart - t_start.QuadPart) * 1000.0 / f.QuadPart);
    }
}

/* CRI's global lock (enter 0x140120, leave 0x140160): a nesting count at
 * 0x270694, with the first entry raising the thread's priority and taking
 * semaphore 0x28C180. A thread that finds the count non-zero assumes it is
 * the holder and goes straight in. On the console's one CPU only the holder
 * can be running at that priority, so that holds; here guest threads run on
 * several cores at once, a second thread walked in while another was filling
 * a handle in the table at 0x2853E0, and called the handle's callback while
 * it was still the default 0x141950 (a jmp-to-self): ICALL failure, then a
 * crash. A recursive host lock around both keeps a second thread out. The
 * wait is bounded so that a holder that blocks inside (which on the console
 * would let others in) cannot deadlock it; that case is logged. */
extern void sub_00140120_gen(void);
extern void sub_00140160_gen(void);
static CRITICAL_SECTION g_cri_lock;
static INIT_ONCE g_cri_lock_once = INIT_ONCE_STATIC_INIT;
static __thread int g_cri_lock_held;   /* host lock depth on this thread */

static BOOL CALLBACK cri_lock_init(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once; (void)param; (void)ctx;
    InitializeCriticalSectionAndSpinCount(&g_cri_lock, 4000);
    return TRUE;
}

void sub_00140120(void)
{
    InitOnceExecuteOnce(&g_cri_lock_once, cri_lock_init, NULL, NULL);
    if (!TryEnterCriticalSection(&g_cri_lock)) {
        ULONGLONG start = GetTickCount64();
        int got = 0;
        while (GetTickCount64() - start < 50)
            if ((got = TryEnterCriticalSection(&g_cri_lock)) != 0)
                break;
            else
                Sleep(0);
        if (!got) {
            static LONG timeouts;
            if (InterlockedIncrement(&timeouts) <= 20)
                fprintf(stderr, "[CRILOCK] thread %lu waited 50 ms; entering without "
                        "the host lock (count %u)\n", GetCurrentThreadId(),
                        MEM32(0x270694));
            sub_00140120_gen();
            return;
        }
    }
    g_cri_lock_held++;
    sub_00140120_gen();
}

void sub_00140160(void)
{
    sub_00140160_gen();
    if (g_cri_lock_held > 0) {
        g_cri_lock_held--;
        LeaveCriticalSection(&g_cri_lock);
    }
}

/* The default callback CRI stores in a new handle (0x141E9E): a jmp to
 * itself, so a call before the title installs its own parks that thread
 * forever on the console. Do the same without spinning a core, and say so. */
void sub_00141950(void)
{
    fprintf(stderr, "[CRILOCK] thread %lu called a CRI handle's default callback "
            "(0x141950); parking it as the console would\n", GetCurrentThreadId());
    fflush(stderr);
    for (;;)
        Sleep(INFINITE);
}

/* XDK D3D's push-buffer helpers, sub_0019DB00 (how far GET is behind a
 * fence), sub_0019DC90 (flush write-combining: set NV_PFB 0x100410 bit 16,
 * spin until clear) and sub_0019DD00 (kick: flush, then write DMA_PUT), with
 * their NV2A register accesses made as direct calls. As generated code each
 * one is a page fault decoded by the MMIO handler, a signal round trip
 * under Wine. XDK D3D's VertexBuffer Lock kicks and waits on every call,
 * and Gun Valkyrie locks shared buffers 5,000-12,000 times a second with
 * the spiders on screen, 20,000-45,000 faults a second. Bodies are the
 * generated ones with only the memory accesses changed; GV_MMIO_DIRECT=0
 * restores plain (faulting) accesses. */
typedef struct NV2AState NV2AState;
extern NV2AState *nv2a_get_state(void);
extern uint64_t nv2a_mmio_read(NV2AState *d, uint64_t addr, unsigned int size);
extern void nv2a_mmio_write(NV2AState *d, uint64_t addr, uint64_t val, unsigned int size);
static int g_mmio_direct = -1;

static inline int gv_mmio_direct(void)
{
    if (g_mmio_direct < 0) {
        const char *e = getenv("GV_MMIO_DIRECT");
        g_mmio_direct = !(e && e[0] == '0') && nv2a_get_state() != NULL;
    }
    return g_mmio_direct;
}

static inline uint32_t gv_rd32(uint32_t va)
{
    if (va - 0xFD000000u < 0x01000000u && gv_mmio_direct())
        return (uint32_t)nv2a_mmio_read(nv2a_get_state(), va - 0xFD000000u, 4);
    return MEM32(va);
}

static inline void gv_wr32(uint32_t va, uint32_t val)
{
    if (va - 0xFD000000u < 0x01000000u && gv_mmio_direct()) {
        nv2a_mmio_write(nv2a_get_state(), va - 0xFD000000u, val, 4);
        return;
    }
    MEM32(va) = val;
}
#define GV_RD32(a) gv_rd32((uint32_t)(a))
#define GV_WR32(a, v) gv_wr32((uint32_t)(a), (uint32_t)(v))

void sub_0019DB00(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;

loc_0019DB00: ;
    eax = GV_RD32(ecx + 0x2264);
    eax = GV_RD32(eax + 0x44);
    PUSH32(esp, esi);
    esi = GV_RD32(ecx + 0x24);
    eax = eax | 0x80000000u;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(esi) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, esi (32-bit) */
    if (CMP_B(_fa, _fb)) goto loc_0019DB1B; /* jb: below (unsigned <) */

loc_0019DB16: ;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(GV_RD32(ecx + 0x28)) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, GV_RD32(ecx + 0x28) (32-bit) */
    if (CMP_B(_fa, _fb)) goto loc_0019DB2F; /* jb: below (unsigned <) */

loc_0019DB1B: ;
    eax = GV_RD32(ecx + 0x438);
    eax = GV_RD32(eax + 0x324C);
    eax = eax & 0xFFFFFFFEu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax | 0x80000000u;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */

loc_0019DB2F: ;
    PUSH32(esp, edi);
    edi = GV_RD32(ecx);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(edi) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, edi (32-bit) */
    esi = eax;
    if (CMP_A(_fa, _fb)) goto loc_0019DB3D; /* ja: above (unsigned >) */

loc_0019DB38: ;
    esi = GV_RD32(ecx + 0x44);
    esi = esi + eax;

loc_0019DB3D: ;
    eax = GV_RD32(edx + 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(edi) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, edi (32-bit) */
    if (CMP_A(_fa, _fb)) goto loc_0019DB47; /* ja: above (unsigned >) */

loc_0019DB44: ;
    eax = eax + GV_RD32(ecx + 0x44);

loc_0019DB47: ;
    eax = eax - esi;
    POP32(esp, edi);
    if (((int32_t)(eax) >= 0)) goto loc_0019DB50; /* jns: not sign (positive) */

loc_0019DB4C: ;
    eax = 0; /* xor self */
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* xor result flags */
    POP32(esp, esi);
    esp += 4; return; /* ret */

loc_0019DB50: ;
    edx = GV_RD32(edx + 8);
    edx = edx - GV_RD32(ecx + 0x2AB8);
    if (((int32_t)(edx) >= 0)) goto loc_0019DB5D; /* jns: not sign (positive) */

loc_0019DB5B: ;
    edx = 0; /* xor self */
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* xor result flags */

loc_0019DB5D: ;
    eax = eax + edx;
    POP32(esp, esi);
    esp += 4; return; /* ret */

}

void sub_0019DC90(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;

loc_0019DC90: ;
    eax = GV_RD32(0x1AC6F0);
    eax = GV_RD32(eax + 0x2268);
    /* sfence */
    ecx = GV_RD32(eax + 0x100410);
    ecx = ecx | 0x10000;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */
    GV_WR32(eax + 0x100410, ecx);

loc_0019DCB0: ;
    _fa = (uint32_t)(GV_RD32(eax + 0x100410)) & 0xFFFFFFFFu; _fb = (uint32_t)(0x10000) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test GV_RD32(eax + 0x100410), 0x10000 (32-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0019DCB0; /* jne: not equal / not zero */

loc_0019DCBC: ;
    esp += 4; return; /* ret */

}

void sub_0019DD00(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;

loc_0019DD00: ;
    PUSH32(esp, ecx);
    MEM32(esp) = ecx;
    eax = GV_RD32(ecx + 8);
    _fa = (uint32_t)(HI8(eax)) & 0xFFu; _fb = (uint32_t)(0x20) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test HI8(eax), 0x20 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0019DD87; /* jne: not equal / not zero */

loc_0019DD0D: ;
    _fa = (uint32_t)(LO8(eax)) & 0xFFu; _fb = (uint32_t)(4) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(eax), 4 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0019DD19; /* je: equal / zero */

loc_0019DD11: ;
    ecx = GV_RD32(ecx + 0x35C);
    goto loc_0019DD1B;

loc_0019DD19: ;
    ecx = GV_RD32(ecx);

loc_0019DD1B: ;
    eax = GV_RD32(0x1AC6F0);
    eax = GV_RD32(eax + 0x2268);
    /* sfence */
    edx = GV_RD32(eax + 0x100410);
    edx = edx | 0x10000;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */
    GV_WR32(eax + 0x100410, edx);
    goto loc_0019DD40;

    /* nop */

loc_0019DD40: ;
    _fa = (uint32_t)(GV_RD32(eax + 0x100410)) & 0xFFFFFFFFu; _fb = (uint32_t)(0x10000) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test GV_RD32(eax + 0x100410), 0x10000 (32-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0019DD40; /* jne: not equal / not zero */

loc_0019DD4C: ;
    eax = MEM32(esp);
    eax = GV_RD32(eax + 0x2264);
    edx = ecx;
    edx = edx & 0x3FFFFFF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    GV_WR32(eax + 0x40, edx);
    edx = MEM32(esp);
    GV_WR32(edx + 0x2C, ecx);
    eax = GV_RD32(0x1A95D0);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test eax, eax (32-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0019DDE2; /* je: equal / zero */

loc_0019DD71: ;
    PUSH32(esp, 0x0019DD76u); sub_0019C4A0(); /* call 0x0019C4A0 */

loc_0019DD76: ;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test eax, eax (32-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0019DD71; /* jne: not equal / not zero */

loc_0019DD7A: ;
    eax = MEM32(esp);
    GV_WR32(eax + 8, GV_RD32(eax + 8) | 0x2000);
    _fa = (uint32_t)(GV_RD32(eax + 8)) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */
    POP32(esp, ecx);
    esp += 4; return; /* ret */

loc_0019DD87: ;
    eax = 0x1A95C8;
    eax = eax - 0x40;
    GV_WR32(ecx + 0x2264, eax);
    ecx = MEM32(esp);
    eax = GV_RD32(ecx);
    ecx = GV_RD32(ecx + 0x2264);
    eax = eax & 0x3FFFFFF;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    GV_WR32(ecx + 0x40, eax);
    edx = MEM32(esp);
    ecx = GV_RD32(edx + 0x2264);
    GV_WR32(ecx + 0x44, eax);
    eax = MEM32(esp);
    edx = GV_RD32(eax + 0x30);
    eax = GV_RD32(eax + 0x34);
    edx = edx - 2;
    GV_WR32(eax, edx);
    eax = MEM32(esp);
    ecx = GV_RD32(eax + 0x2ABC);
    GV_WR32(eax + 0x2458, ecx);
    eax = MEM32(esp);
    edx = GV_RD32(eax + 0x40);
    GV_WR32(eax + 0x2AB8, edx);

loc_0019DDE2: ;
    POP32(esp, ecx);
    esp += 4; return; /* ret */

}

/* XDK D3D VertexBuffer Lock(vb, offset, size, ppData, flags), stdcall
 * (ret 20): the generated body, except that a still-bound buffer is copied
 * for the draws already queued (nv2a_vbsnap_push) instead of waiting for the
 * GPU to go idle in sub_0019E210 (BlockOnResource). See nv2a_core.c "Vertex
 * buffer snapshots". The copy is tagged with the PUT the kick below writes,
 * which is what BlockOnResource would have kicked before waiting; draws
 * after it read the rewritten buffer as usual. Unbound buffers keep the
 * original path (it waits on the buffer's own, usually long passed, fence).
 * GV_VBSNAP=0 restores waiting. */
extern int nv2a_vbsnap_push(uint32_t phys, uint32_t size, uint32_t retire_put);
extern uint32_t xbox_AllocationSize(uint32_t xbox_va);

static int gv_vbsnap_lock(uint32_t vb)
{
    static int on = -1;
    if (on < 0) {
        const char *e = getenv("GV_VBSNAP");
        on = !(e && e[0] == '0');
        fprintf(stderr, "[VBSNAP] %s\n", on ? "bound vertex buffers are copied on Lock"
                                            : "off: Lock waits for the GPU (GV_VBSNAP=0)");
    }
    if (!on || !gv_mmio_direct())
        return 0;
    uint32_t dev = MEM32(0x1AC6F0);
    if (!dev || !(MEM32(vb) & 0x780000u))
        return 0;
    uint32_t mode = MEM32(dev + 8);
    if (mode & 0x2000u)
        return 0;
    /* What sub_0019DD00 is about to write to DMA_PUT. */
    uint32_t retire = ((mode & 4u) ? MEM32(dev + 0x35C) : MEM32(dev)) & 0x3FFFFFFu;
    if (retire == (uint32_t)nv2a_mmio_read(nv2a_get_state(), 0x800040, 4))
        return 0;   /* nothing new to kick: the tag would never be reached */
    uint32_t data = MEM32(vb + 4);
    uint32_t size = xbox_AllocationSize(data | 0x80000000u);
    {
        static unsigned logged;
        if (logged < 16) {
            logged++;
            fprintf(stderr, "[VBSNAP] lock vb=%08X data=%08X size=%u retire=%08X\n",
                    vb, data, size, retire);
        }
    }
    if (!size || nv2a_vbsnap_push(data & 0x3FFFFFFu, size, retire))
        return 0;
    ecx = dev;
    PUSH32(esp, 0x001A0B2Eu); sub_0019DD00();   /* kick */
    return 1;
}

void sub_001A0AF0(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs; (void)_flags;

    PUSH32(esp, ebx);
    SET_LO8(ebx, MEM8(esp + 0x18));
    _fa = (uint32_t)(LO8(ebx)) & 0xFFu; _fb = (uint32_t)(0x10) & 0xFFu;
    PUSH32(esp, esi);
    if (TEST_NZ(_fa, _fb)) goto loc_001A0B1F; /* D3DLOCK 0x10: no cache invalidate */

    esi = MEM32(0x1AC6F0);
    eax = MEM32(esi);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(MEM32(esi + 4)) & 0xFFFFFFFFu;
    if (CMP_B(_fa, _fb)) goto loc_001A0B0D;
    PUSH32(esp, 0x001A0B0Du); sub_0019E110(); /* make space */

loc_001A0B0D: ;
    MEM32(eax) = 0x41710;   /* NV097 0x1710: invalidate vertex cache */
    MEM32(eax + 4) = 0;
    eax = eax + 8;
    MEM32(esi) = eax;

loc_001A0B1F: ;
    _fa = (uint32_t)(LO8(ebx)) & 0xFFu; _fb = (uint32_t)(0xA0) & 0xFFu;
    esi = MEM32(esp + 0xC);
    if (TEST_NZ(_fa, _fb)) goto loc_001A0B2E; /* flags 0x20/0x80: no wait */
    if (!gv_vbsnap_lock(esi)) {
        /* Time left waiting here, reported every 5 s. */
        static LARGE_INTEGER freq, last;
        static double wait_ms;
        static unsigned waits;
        LARGE_INTEGER a, b;
        QueryPerformanceCounter(&a);
        PUSH32(esp, esi);
        PUSH32(esp, 0x001A0B2Eu); sub_0019E210(); /* BlockOnResource */
        QueryPerformanceCounter(&b);
        if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); last = b; }
        wait_ms += (double)(b.QuadPart - a.QuadPart) * 1000.0 / freq.QuadPart;
        waits++;
        if (b.QuadPart - last.QuadPart > 5 * freq.QuadPart) {
            fprintf(stderr, "[VBSNAP] Lock still waited %u times, %.0f ms in 5 s\n",
                    waits, wait_ms);
            wait_ms = 0; waits = 0; last = b;
        }
    }

loc_001A0B2E: ;
    PUSH32(esp, esi);
    PUSH32(esp, 0x001A0B34u); sub_001A0520(); /* data | 0x80000000 */
    eax = eax + MEM32(esp + 0x10);
    ecx = MEM32(esp + 0x18);
    POP32(esp, esi);
    MEM32(ecx) = eax;
    POP32(esp, ebx);
    esp += 24; return; /* ret 20 */
}

/* GV_PADPROBE=1 (temporary): who reads the joystick state, and the values. */
static void gv_getdevicestate(void)
{
    static int enabled = -1;
    static uint32_t seen[16];
    static unsigned calls;
    uint32_t ret = MEM32(esp), size = MEM32(esp + 8), buf = MEM32(esp + 12);
    uint32_t s1 = MEM32(esp + 16), s2 = MEM32(esp + 20), s3 = MEM32(esp + 24);
    if (enabled < 0) enabled = getenv("GV_PADPROBE") != NULL;
    sub_0016A2C0();
    if (!enabled) return;
    int k;
    for (k = 0; k < 16 && seen[k] && seen[k] != ret; k++) {}
    if (k < 16 && !seen[k]) {
        seen[k] = ret;
        fprintf(stderr, "[PADPROBE] caller ret=%08X size=%u buf=%08X stack %08X %08X %08X\n",
                ret, size, buf, s1, s2, s3);
    }
    {
        static uint32_t last_mgr;
        uint32_t mgr = MEM32(0x002452A8u);
        if (mgr && mgr != last_mgr && mgr < 0x04000000u) {
            uint32_t vt = MEM32(mgr);
            last_mgr = mgr;
            fprintf(stderr, "[PADPROBE] playermgr=%08X vt=%08X slot40=%08X slot64=%08X\n",
                    mgr, vt, MEM32(vt + 0x40), MEM32(vt + 100));
        }
    }
    /* Snapshot: player slot object, its entity, and the view matrix. */
    {
        static FILE *snap;
        static unsigned n;
        uint32_t mgr = MEM32(0x002452A8u);
        if (!snap) snap = fopen("gv_padprobe.bin", "wb");
        if (snap && mgr && mgr < 0x04000000u && (calls % 4) == 0) {
            uint32_t a = MEM32(mgr + 8), e = a ? MEM32(a + 8) : 0;
            uint32_t m = MEM32(MEM32(0x00270F2Cu));
            if (a && e && a < 0x04000000u && e < 0x04000000u && m && m < 0x04000000u) {
                uint32_t hdr[4] = { 0x47565042u, calls, a, e };
                /* GV_WATCHW_LATE=<hex offset>: watch player object + offset. */
                if (getenv("GV_WATCHW_LATE"))
                    gv_watch_arm_at(a + (uint32_t)strtoul(getenv("GV_WATCHW_LATE"), NULL, 16));
                fwrite(hdr, 4, 4, snap);
                fwrite((void *)(uintptr_t)(m + g_xbox_mem_offset), 1, 64, snap);
                fwrite((void *)(uintptr_t)(a + g_xbox_mem_offset), 1, 0x3000, snap);
                fwrite((void *)(uintptr_t)(e + g_xbox_mem_offset), 1, 0x800, snap);
                if ((++n % 256) == 0) fflush(snap);
            }
        }
    }
    if ((++calls % 30) == 0 && size >= 0x20)
        fprintf(stderr, "[PADPROBE] ret=%08X lX=%d lY=%d s0=%d s1=%d pov=%d\n", ret,
                (int)MEM32(buf), (int)MEM32(buf + 4), (int)MEM32(buf + 0x18),
                (int)MEM32(buf + 0x1C), (int)MEM32(buf + 0x20));
}

/* sub_00154740: the camera projection builder (ecx = camera; widescreen and
 * field of view, src/mods/gv_mods.c gv_projection_pre/post). Defined outright
 * so the regenerated code's direct calls reach it: a wrapper that calls
 * sub_X_gen would not be (the lifter names every direct call sub_X_gen).
 * gv_cam_projection_body below is the lifted body, unchanged. */
static void gv_cam_projection_body(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

loc_00154740: ;
    PUSH32(esp, ecx);
    fp_push(MEMF(ecx + 0x58)); /* fld float */
    eax = MEM32(0x271278);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test eax, eax (32-bit) */
    fp_top() = fp_top() * MEMF(ecx + 0x54); /* fmul dword ptr [ecx + 0x54] */
    fp_push((double)SMEM32(0x271278)); /* fild */
    if (CMP_GE(_fas & _fbs, 0)) goto loc_0015475C; /* jge: greater or equal (signed >=) */

loc_00154756: ;
    fp_top() = fp_top() + MEMF(0x1B4EF4); /* fadd dword ptr [0x1b4ef4] */

loc_0015475C: ;
    edx = MEM32(0x27127C);
    fp_push((double)SMEM32(0x27127C)); /* fild */
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu; _fb = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* test edx, edx (32-bit) */
    if (CMP_GE(_fas & _fbs, 0)) goto loc_00154772; /* jge: greater or equal (signed >=) */

loc_0015476C: ;
    fp_top() = fp_top() + MEMF(0x1B4EF4); /* fadd dword ptr [0x1b4ef4] */

loc_00154772: ;
    fp_top() = fp_top() * MEMF(ecx + 0x60); /* fmul dword ptr [ecx + 0x60] */
    edx = MEM32(0x22ACD4);
    PUSH32(esp, 0x22ACD0);
    PUSH32(esp, 1);
    fp_st1() = fp_st1() / fp_top(); fp_pop(); /* fdivp st(1) */
    MEMF(0x22ACE4) = (float)fp_top(); fp_pop(); /* fstp */
    MEMF(0x22ACF8) = (float)fp_top(); /* fst */
    eax = MEM32(ecx + 0x54);
    MEM32(0x22ACFC) = eax;
    fp_top() = fp_top() * MEMF(ecx + 0x40); /* fmul dword ptr [ecx + 0x40] */
    eax = MEM32(0x22ACD8);
    fp_top() = MEMF(ecx + 0x4C) - fp_top(); /* fsubr dword ptr [ecx + 0x4c] */
    ecx = MEM32(0x22ACD0);
    MEM32(0x271298) = ecx;
    ecx = MEM32(0x22ACDC);
    MEM32(0x27129C) = edx;
    MEMF(0x22AD08) = (float)fp_top(); fp_pop(); /* fstp */
    edx = MEM32(0x22ACE0);
    MEM32(0x2712A0) = eax;
    eax = MEM32(0x22ACE4);
    MEM32(0x2712A4) = ecx;
    ecx = MEM32(0x22ACE8);
    MEM32(0x2712A8) = edx;
    edx = MEM32(0x22ACEC);
    MEM32(0x2712AC) = eax;
    eax = MEM32(0x22ACF0);
    MEM32(0x2712B0) = ecx;
    ecx = MEM32(0x22ACF4);
    MEM32(0x2712B4) = edx;
    edx = MEM32(0x22ACF8);
    MEM32(0x2712B8) = eax;
    eax = MEM32(0x22ACFC);
    MEM32(0x2712BC) = ecx;
    ecx = MEM32(0x22AD00);
    MEM32(0x2712C0) = edx;
    edx = MEM32(0x22AD04);
    MEM32(0x2712C4) = eax;
    eax = MEM32(0x22AD08);
    MEM32(0x2712C8) = ecx;
    ecx = MEM32(0x22AD0C);
    MEM32(0x2712CC) = edx;
    MEM32(0x2712D0) = eax;
    MEM32(0x2712D4) = ecx;
    PUSH32(esp, 0x00154859u); sub_0019AFE0(); /* call 0x0019AFE0 */

loc_00154859: ;
    eax = 0; /* xor self */
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* xor result flags */
    POP32(esp, ecx);
    esp += 4; return; /* ret */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}


void sub_00154740(void)
{
    uint32_t cam = ecx;
    gv_projection_pre(cam);
    gv_cam_projection_body();
    gv_projection_post(cam);
}

/* sub_00154310: the view cone the game culls with (ecx = camera; planes at
 * 0x271218-0x271234 from the camera's angle +0x48, w-scale +0x54, +0x60
 * and focal length +0x50). Defined outright like sub_00154740 above, so the mods can widen
 * the cone to the picture for this call only (gv_cone_pre/post); the lifted
 * body is gv_cam_cone_body below, unchanged. */
static void gv_cam_cone_body(void)
{
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

loc_00154310: ;
    PUSH32(esp, ecx);
    PUSH32(esp, esi);
    esi = ecx;
    PUSH32(esp, edi);
    edi = MEM32(esi + 0x48);
    edi = (uint32_t)((int32_t)(int32_t)edi >> 1);
    ecx = edi;
    PUSH32(esp, 0x00154321u); sub_0014C290(); /* call 0x0014C290 */

loc_00154321: ;
    fp_top() = MEMF(0x1C05C0) / fp_top(); /* fdivr dword ptr [0x1c05c0] */
    ecx = edi;
    MEMF(0x271220) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(esi + 0x54)); /* fld float */
    fp_top() = -fp_top(); /* fchs */
    MEMF(0x271224) = (float)fp_top(); fp_pop(); /* fstp */
    PUSH32(esp, 0x0015433Fu); sub_0014C290(); /* call 0x0014C290 */

loc_0015433F: ;
    fp_top() = MEMF(0x1C05C0) / fp_top(); /* fdivr dword ptr [0x1c05c0] */
    ecx = MEM32(0x27127C);
    ecx = ecx >> 1;
    MEM32(esp + 8) = ecx;
    MEMF(0x271228) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push((double)SMEM32(esp + 8)); /* fild */
    eax = MEM32(esi + 0x54);
    MEM32(0x27122C) = eax;
    edx = MEM32(esi + 0x50);
    PUSH32(esp, edx);
    fp_top() = fp_top() * MEMF(esi + 0x60); /* fmul dword ptr [esi + 0x60] */
    MEMF(esp + 0xC) = (float)fp_top(); fp_pop(); /* fstp */
    eax = MEM32(esp + 0xC);
    PUSH32(esp, eax);
    PUSH32(esp, 0x00154378u); sub_0014C540(); /* call 0x0014C540 */

loc_00154378: ;
    edi = eax;
    esp = esp + 8;
    ecx = edi;
    PUSH32(esp, 0x00154384u); sub_0014C290(); /* call 0x0014C290 */

loc_00154384: ;
    fp_top() = MEMF(0x1C05C0) / fp_top(); /* fdivr dword ptr [0x1c05c0] */
    ecx = MEM32(0x271278);
    ecx = ecx >> 1;
    MEMF(0x271218) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(esp + 8)); /* fld float */
    fp_top() = fp_top() * MEMF(esi + 0x54); /* fmul dword ptr [esi + 0x54] */
    MEM32(esp + 8) = ecx;
    ecx = edi;
    fp_top() = fp_top() / (double)SMEM32(esp + 8); /* fidiv dword ptr [esp + 8] */
    MEMF(0x27121C) = (float)fp_top(); fp_pop(); /* fstp */
    PUSH32(esp, 0x001543B4u); sub_0014C290(); /* call 0x0014C290 */

loc_001543B4: ;
    fp_top() = MEMF(0x1C05C0) / fp_top(); /* fdivr dword ptr [0x1c05c0] */
    POP32(esp, edi);
    MEMF(0x271230) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(0x27121C)); /* fld float */
    fp_top() = -fp_top(); /* fchs */
    MEMF(0x271234) = (float)fp_top(); fp_pop(); /* fstp */
    edx = MEM32(esi + 0x64);
    eax = MEM32(esi + 0x40);
    MEM32(0x22ACC4) = eax;
    ecx = MEM32(esi + 0x44);
    MEM32(0x271238) = edx;
    MEM32(0x22ACC8) = ecx;
    POP32(esp, esi);
    POP32(esp, ecx);
    esp += 4; return; /* ret */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}


void sub_00154310(void)
{
    uint32_t cam = ecx;
    gv_cone_pre(cam);
    gv_cam_cone_body();
    gv_cone_post(cam);
}

/* The HUD object's per-frame update (vtable entry 0x0003F1E0 at .rdata
 * 0x1C4264: this -= [this-4], then jmp sub_0003EE30). sub_0003EE30 eases
 * the gauge values, plays the warning sound and draws the HUD through three
 * calls: sub_0003E710 (gauges, radar, counters), sub_0003D9B0 (shown while
 * flags & 0xC) and sub_0003B220. Hide HUD (src/mods, gv_hud_hidden) skips
 * those three draws and keeps the rest. gv_hud_update_body is the lifted
 * sub_0003EE30 (from src/recomp/gen, 2026-12-15) with only those calls
 * changed: when hidden the call is skipped and its return address and
 * arguments popped as the callee would (ret 12 / 16 / 12). The generated
 * sub_0003EE30 stays as it is; nothing else calls it. */
static void gv_hud_update_body(void)
{
    const int hud_hide = gv_hud_hidden();
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

loc_0003EE30: ;
    PUSH32(esp, ebx);
    PUSH32(esp, esi);
    esi = ecx;
    ecx = MEM32(0x2452A8);
    ebx = 0; /* xor self */
    _fa = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* xor result flags */
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, ebx (32-bit) */
    PUSH32(esp, edi);
    if (CMP_EQ(_fa, _fb)) goto loc_0003EE99; /* je: equal / zero */

loc_0003EE41: ;
    eax = MEM32(ecx);
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, ebx);
    { uint32_t _icall_target = MEM32(eax + 0x40); PUSH32(esp, 0x0003EE47u); RECOMP_ICALL_SAFE(_icall_target, _icall_esp); } /* indirect call */
    }

loc_0003EE47: ;
    edi = eax;
    ecx = MEM32(edi + 0x190);
    MEM32(esi + -1032) = ecx;
    edx = MEM32(edi + 0x1B4);
    ecx = esi + -1172;
    PUSH32(esp, edx);
    PUSH32(esp, 0x0003EE67u); sub_0003AC60(); /* call 0x0003AC60 */

loc_0003EE67: ;
    eax = MEM32(edi + 0x214);
    _fa = (uint32_t)(MEM32(ecx + 0x110)) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(ecx + 0x110), eax (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003EE87; /* je: equal / zero */

loc_0003EE75: ;
    MEM32(ecx + 0x110) = eax;
    MEM32(ecx + 0x124) = ebx;
    MEM32(ecx + 0x128) = ebx;

loc_0003EE87: ;
    fp_push(MEMF(edi + 0x20C)); /* fld float */
    fp_top() = fp_top() / MEMF(0x1C4130); /* fdiv dword ptr [0x1c4130] */
    MEMF(esi + -1028) = (float)fp_top(); fp_pop(); /* fstp */

loc_0003EE99: ;
    edi = MEM32(esi + -1036);
    eax = MEM32(esi + -988);
    ecx = MEM32(esi + -992);
    edi++;
    _fa = (uint32_t)(edi) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* inc result flags */
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    MEM32(esi + -1036) = edi;
    if (CMP_EQ(_fa, _fb)) goto loc_0003EEE1; /* je: equal / zero */

loc_0003EEB6: ;
    eax = eax - ecx;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFF : 0; /* cdq */
    if (CMP_LE(_fas, _fbs)) goto loc_0003EED0; /* jle: less or equal (signed <=) */

loc_0003EEBD: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EEDF; /* jne: not equal / not zero */

loc_0003EEC9: ;
    eax = 1;
    goto loc_0003EEDF;

loc_0003EED0: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EEDF; /* jne: not equal / not zero */

loc_0003EEDC: ;
    eax = eax | 0xFFFFFFFFu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */

loc_0003EEDF: ;
    ecx = ecx + eax;

loc_0003EEE1: ;
    eax = MEM32(esi + -980);
    MEM32(esi + -992) = ecx;
    ecx = MEM32(esi + -984);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003EF22; /* je: equal / zero */

loc_0003EEF7: ;
    eax = eax - ecx;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFF : 0; /* cdq */
    if (CMP_LE(_fas, _fbs)) goto loc_0003EF11; /* jle: less or equal (signed <=) */

loc_0003EEFE: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EF20; /* jne: not equal / not zero */

loc_0003EF0A: ;
    eax = 1;
    goto loc_0003EF20;

loc_0003EF11: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EF20; /* jne: not equal / not zero */

loc_0003EF1D: ;
    eax = eax | 0xFFFFFFFFu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */

loc_0003EF20: ;
    ecx = ecx + eax;

loc_0003EF22: ;
    eax = MEM32(esi + -960);
    MEM32(esi + -984) = ecx;
    ecx = MEM32(esi + -964);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003EF63; /* je: equal / zero */

loc_0003EF38: ;
    eax = eax - ecx;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFF : 0; /* cdq */
    if (CMP_LE(_fas, _fbs)) goto loc_0003EF52; /* jle: less or equal (signed <=) */

loc_0003EF3F: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EF61; /* jne: not equal / not zero */

loc_0003EF4B: ;
    eax = 1;
    goto loc_0003EF61;

loc_0003EF52: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EF61; /* jne: not equal / not zero */

loc_0003EF5E: ;
    eax = eax | 0xFFFFFFFFu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */

loc_0003EF61: ;
    ecx = ecx + eax;

loc_0003EF63: ;
    eax = MEM32(esi + -952);
    MEM32(esi + -964) = ecx;
    ecx = MEM32(esi + -956);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003EFA4; /* je: equal / zero */

loc_0003EF79: ;
    eax = eax - ecx;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    edx = ((int32_t)eax < 0) ? 0xFFFFFFFF : 0; /* cdq */
    if (CMP_LE(_fas, _fbs)) goto loc_0003EF93; /* jle: less or equal (signed <=) */

loc_0003EF80: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EFA2; /* jne: not equal / not zero */

loc_0003EF8C: ;
    eax = 1;
    goto loc_0003EFA2;

loc_0003EF93: ;
    edx = edx & 0xF;
    _fa = (uint32_t)(edx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    eax = eax + edx;
    eax = (uint32_t)((int32_t)(int32_t)eax >> 4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003EFA2; /* jne: not equal / not zero */

loc_0003EF9F: ;
    eax = eax | 0xFFFFFFFFu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */

loc_0003EFA2: ;
    ecx = ecx + eax;

loc_0003EFA4: ;
    _fa = (uint32_t)(MEM32(esi + -856)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(esi + -856), ebx (32-bit) */
    MEM32(esi + -956) = ecx;
    if (CMP_EQ(_fa, _fb)) goto loc_0003EFD2; /* je: equal / zero */

loc_0003EFB2: ;
    eax = MEM32(esi + -844);
    ecx = MEM32(esi + -848);
    edx = MEM32(esi + -852);
    PUSH32(esp, eax);
    PUSH32(esp, ecx);
    PUSH32(esp, edx);
    ecx = esi + -1172;
    PUSH32(esp, 0x0003EFD2u); { if (hud_hide) esp += 16; else sub_0003E710(); } /* call 0x0003E710 */

loc_0003EFD2: ;
    edx = MEM32(esi + -828);
    ecx = MEM32(esi + -808);
    eax = edx;
    eax = eax & 0xC;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003EFF3; /* je: equal / zero */

loc_0003EFE7: ;
    if (CMP_BE(_fa, _fb)) goto loc_0003EFEC; /* jbe: below or equal (unsigned <=) */

loc_0003EFE9: ;
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* dec result flags */
    goto loc_0003EFED;

loc_0003EFEC: ;
    ecx++;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* inc result flags */

loc_0003EFED: ;
    MEM32(esi + -808) = ecx;

loc_0003EFF3: ;
    _fa = (uint32_t)(LO8(edx)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test LO8(edx), 1 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0003F019; /* je: equal / zero */

loc_0003EFF8: ;
    eax = MEM32(esi + -816);
    ecx = MEM32(esi + -820);
    PUSH32(esp, eax);
    eax = MEM32(esi + -824);
    PUSH32(esp, ecx);
    PUSH32(esp, eax);
    PUSH32(esp, edx);
    ecx = esi + -1172;
    PUSH32(esp, 0x0003F019u); { if (hud_hide) esp += 20; else sub_0003D9B0(); } /* call 0x0003D9B0 */

loc_0003F019: ;
    _fa = (uint32_t)(MEM32(esi + -708)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(esi + -708), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F087; /* jne: not equal / not zero */

loc_0003F021: ;
    eax = MEM32(0x2452A4);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003F087; /* je: equal / zero */

loc_0003F02A: ;
    _fa = (uint32_t)(MEM32(eax + 0xA1C)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0xA1C), ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003F087; /* je: equal / zero */

loc_0003F032: ;
    MEM32(esi + -8) = 0x258;
    eax = MEM32(0x233D90);
    _fa = (uint32_t)(MEM32(eax)) & 0xFFFFFFFFu; _fb = (uint32_t)(0x15) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax), 0x15 (32-bit) */
    if (CMP_GE(_fas, _fbs)) goto loc_0003F087; /* jge: greater or equal (signed >=) */

loc_0003F043: ;
    _fa = (uint32_t)(MEM32(eax + 0x90)) & 0xFFFFFFFFu; _fb = (uint32_t)(0xA) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x90), 0xA (32-bit) */
    if (CMP_BE(_fa, _fb)) goto loc_0003F07A; /* jbe: below or equal (unsigned <=) */

loc_0003F04C: ;
    _fa = (uint32_t)(MEM32(esi + -700)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(esi + -700), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F07A; /* jne: not equal / not zero */

loc_0003F054: ;
    eax = MEM32(esi + -696);
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp eax, ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003F07A; /* je: equal / zero */

loc_0003F05E: ;
    eax--;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* dec result flags */
    MEM32(esi + -696) = eax;
    ecx = MEM32(0x233CA4);
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003F07A; /* je: equal / zero */

loc_0003F06F: ;
    edx = MEM32(ecx);
    { uint32_t _icall_esp = g_esp;
    PUSH32(esp, ebx);
    PUSH32(esp, 0x106);
    { uint32_t _icall_target = MEM32(edx + 0x2C); PUSH32(esp, 0x0003F07Au); RECOMP_ICALL_SAFE(_icall_target, _icall_esp); } /* indirect call */
    }

loc_0003F07A: ;
    eax = MEM32(esi + -768);
    eax = eax | 0x40000;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* or result flags */
    goto loc_0003F09C;

loc_0003F087: ;
    eax = MEM32(esi + -768);
    MEM32(esi + -696) = 2;
    eax = eax & 0xFFFBFFFFu;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */

loc_0003F09C: ;
    PUSH32(esp, 0x3F800000);
    PUSH32(esp, ebx);
    PUSH32(esp, ebx);
    ecx = esi + -1172;
    MEM32(esi + -768) = eax;
    PUSH32(esp, 0x0003F0B4u); { if (hud_hide) esp += 16; else sub_0003B220(); } /* call 0x0003B220 */

loc_0003F0B4: ;
    eax = MEM32(0x233CA0);
    ecx = MEM32(eax + 0x2A4);
    _fa = (uint32_t)(HI8(ecx)) & 0xFFu; _fb = (uint32_t)(4) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test HI8(ecx), 4 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0003F0CB; /* je: equal / zero */

loc_0003F0C4: ;
    MEM32(esi + -768) = MEM32(esi + -768) ^ 0x10;
    _fa = (uint32_t)(MEM32(esi + -768)) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* xor result flags */

loc_0003F0CB: ;
    MEM32(esi + -804) = MEM32(esi + -804) + 0x800;
    MEM32(esi + -12) = ebx;
    eax = esi + -636;
    ecx = 4;

loc_0003F0E3: ;
    _fa = (uint32_t)(MEM32(eax)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F0EC; /* jne: not equal / not zero */

loc_0003F0E7: ;
    MEM32(eax + -4) = ebx;
    goto loc_0003F0EE;

loc_0003F0EC: ;
    MEM32(eax) = ebx;

loc_0003F0EE: ;
    _fa = (uint32_t)(MEM32(eax + 0x14)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x14), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F0F8; /* jne: not equal / not zero */

loc_0003F0F3: ;
    MEM32(eax + 0x10) = ebx;
    goto loc_0003F0FB;

loc_0003F0F8: ;
    MEM32(eax + 0x14) = ebx;

loc_0003F0FB: ;
    _fa = (uint32_t)(MEM32(eax + 0x28)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x28), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F105; /* jne: not equal / not zero */

loc_0003F100: ;
    MEM32(eax + 0x24) = ebx;
    goto loc_0003F108;

loc_0003F105: ;
    MEM32(eax + 0x28) = ebx;

loc_0003F108: ;
    _fa = (uint32_t)(MEM32(eax + 0x3C)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x3C), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F112; /* jne: not equal / not zero */

loc_0003F10D: ;
    MEM32(eax + 0x38) = ebx;
    goto loc_0003F115;

loc_0003F112: ;
    MEM32(eax + 0x3C) = ebx;

loc_0003F115: ;
    _fa = (uint32_t)(MEM32(eax + 0x50)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x50), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F11F; /* jne: not equal / not zero */

loc_0003F11A: ;
    MEM32(eax + 0x4C) = ebx;
    goto loc_0003F122;

loc_0003F11F: ;
    MEM32(eax + 0x50) = ebx;

loc_0003F122: ;
    _fa = (uint32_t)(MEM32(eax + 0x64)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x64), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F12C; /* jne: not equal / not zero */

loc_0003F127: ;
    MEM32(eax + 0x60) = ebx;
    goto loc_0003F12F;

loc_0003F12C: ;
    MEM32(eax + 0x64) = ebx;

loc_0003F12F: ;
    _fa = (uint32_t)(MEM32(eax + 0x78)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x78), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F139; /* jne: not equal / not zero */

loc_0003F134: ;
    MEM32(eax + 0x74) = ebx;
    goto loc_0003F13C;

loc_0003F139: ;
    MEM32(eax + 0x78) = ebx;

loc_0003F13C: ;
    _fa = (uint32_t)(MEM32(eax + 0x8C)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(eax + 0x8C), ebx (32-bit) */
    if (CMP_NE(_fa, _fb)) goto loc_0003F14C; /* jne: not equal / not zero */

loc_0003F144: ;
    MEM32(eax + 0x88) = ebx;
    goto loc_0003F152;

loc_0003F14C: ;
    MEM32(eax + 0x8C) = ebx;

loc_0003F152: ;
    eax = eax + 0xA0;
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* dec result flags */
    if ((_fa != 0)) goto loc_0003F0E3; /* jne: not equal / not zero */

loc_0003F15A: ;
    _fa = (uint32_t)(MEM32(esi + -840)) & 0xFFFFFFFFu; _fb = (uint32_t)(ebx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp MEM32(esi + -840), ebx (32-bit) */
    if (CMP_EQ(_fa, _fb)) goto loc_0003F1A2; /* je: equal / zero */

loc_0003F162: ;
    _fa = (uint32_t)(MEM8(esi + -768)) & 0xFFu; _fb = (uint32_t)(0x20) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test MEM8(esi + -768), 0x20 (8-bit) */
    if (TEST_Z(_fa, _fb)) goto loc_0003F1A2; /* je: equal / zero */

loc_0003F16B: ;
    fp_push(MEMF(esi + -836)); /* fld float */
    g_fp_cmp = RECOMP_FCMP(fp_top(), MEMF(0x1C42E0)); fp_pop(); /* fcomp dword ptr [0x1c42e0] */
    eax = (eax & 0xFFFF0000u) | (uint32_t)(uint16_t)(((g_fp_top & 7u) << 11) | (g_fp_cmp >= 0x10000 ? ((uint32_t)g_fp_cmp & 0x4700u) : g_fp_cmp == 2 ? 0x4500u : g_fp_cmp < 0 ? 0x0100u : g_fp_cmp > 0 ? 0x0000u : 0x4000u)); /* fnstsw ax <- fpu status */
    _fa = (uint32_t)(HI8(eax)) & 0xFFu; _fb = (uint32_t)(1) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test HI8(eax), 1 (8-bit) */
    if (TEST_NZ(_fa, _fb)) goto loc_0003F18C; /* jne: not equal / not zero */

loc_0003F17E: ;
    POP32(esp, edi);
    MEM32(esi + -836) = 0x3F800000;
    POP32(esp, esi);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

loc_0003F18C: ;
    fp_push(MEMF(esi + -836)); /* fld float */
    POP32(esp, edi);
    fp_top() = fp_top() + MEMF(0x1C2E7C); /* fadd dword ptr [0x1c2e7c] */
    MEMF(esi + -836) = (float)fp_top(); fp_pop(); /* fstp */
    POP32(esp, esi);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

loc_0003F1A2: ;
    fp_push(MEMF(esi + -836)); /* fld float */
    g_fp_cmp = RECOMP_FCMP(fp_top(), MEMF(0x1C2E7C)); fp_pop(); /* fcomp dword ptr [0x1c2e7c] */
    eax = (eax & 0xFFFF0000u) | (uint32_t)(uint16_t)(((g_fp_top & 7u) << 11) | (g_fp_cmp >= 0x10000 ? ((uint32_t)g_fp_cmp & 0x4700u) : g_fp_cmp == 2 ? 0x4500u : g_fp_cmp < 0 ? 0x0100u : g_fp_cmp > 0 ? 0x0000u : 0x4000u)); /* fnstsw ax <- fpu status */
    _fa = (uint32_t)(HI8(eax)) & 0xFFu; _fb = (uint32_t)(0x41) & 0xFFu;
    _fas = (int32_t)(int8_t)(_fa); _fbs = (int32_t)(int8_t)(_fb); /* test HI8(eax), 0x41 (8-bit) */
    if (RECOMP_PARITY8((_fa) & (_fb))) goto loc_0003F1BF; /* jp: parity */

loc_0003F1B5: ;
    POP32(esp, edi);
    MEM32(esi + -836) = ebx;
    POP32(esp, esi);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

loc_0003F1BF: ;
    fp_push(MEMF(esi + -836)); /* fld float */
    POP32(esp, edi);
    fp_top() = fp_top() - MEMF(0x1C2E7C); /* fsub dword ptr [0x1c2e7c] */
    MEMF(esi + -836) = (float)fp_top(); fp_pop(); /* fstp */
    POP32(esp, esi);
    POP32(esp, ebx);
    esp += 4; return; /* ret */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}

static void gv_hud_update(void)
{
    static int seen;
    if (!seen) {
        seen = 1;
        fprintf(stderr, "[HUD] HUD object update this=%08X hidden=%d\n",
                ecx - MEM32(ecx - 4), gv_hud_hidden());
    }
    ecx = ecx - MEM32(ecx - 4);
    gv_hud_scale_begin();
    gv_hud_update_body();
    gv_hud_scale_end();
}

/* sub_000C3BA0: fills one 64-byte sprite record of the 2D sprite renderer
 * (args: record, sprite, parameters, kind; corners in screen pixels at
 * +0x20..+0x3C). Defined outright so the HUD Size mod sees each record it
 * fills (gv_hud_sprite, src/mods); the lifted body is gv_sprite_fill_body
 * below, unchanged. The renderer's methods reach it through
 * recomp_lookup_manual. */
static void gv_sprite_fill_body(void)
{
    int _flags = 0; /* fallback flag var */
    uint32_t _fa = 0, _fb = 0;
    int32_t _fas = 0, _fbs = 0;
    (void)_fa; (void)_fb; (void)_fas; (void)_fbs;
    #define fp_push(v) do { double _fp_value = (v); \
        g_fp_top = (g_fp_top + 7u) & 7u; \
        g_fp_stack[g_fp_top] = _fp_value; } while (0)
    #define fp_pop() (g_fp_top = (g_fp_top + 1u) & 7u)
    #define fp_top() g_fp_stack[g_fp_top]
    #define fp_st(i) g_fp_stack[(g_fp_top + (i)) & 7u]
    #define fp_st1() fp_st(1)

loc_000C3BA0: ;
    eax = MEM32(esp + 0x10);
    ecx = eax;
    PUSH32(esp, esi);
    esi = MEM32(esp + 8);
    ecx = ecx & 0xFFFF0FFFu;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* dec result flags */
    PUSH32(esp, edi);
    edi = MEM32(esp + 0x14);
    if ((_fa == 0)) goto loc_000C3D29; /* je: equal / zero */

loc_000C3BBD: ;
    ecx--;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fas = (int32_t)(int32_t)(_fa); /* dec result flags */
    if ((_fa == 0)) goto loc_000C3C58; /* je: equal / zero */

loc_000C3BC4: ;
    eax = eax & 0xF000;
    _fa = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); /* and result flags */
    PUSH32(esp, ebx);
    ebx = MEM32(esp + 0x14);
    MEM16(esi + 0xA) = LO16(eax);
    MEM32(esi) = ebx;
    ecx = MEM32(edi + 8);
    eax = 0xFF;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_A(_fa, _fb)) goto loc_000C3BE3; /* ja: above (unsigned >) */

loc_000C3BE0: ;
    SET_LO16(eax, LO16(ecx));

loc_000C3BE3: ;
    MEM16(esi + 8) = LO16(eax);
    eax = MEM32(edi + 0xC);
    MEM32(esi + 0x1C) = eax;
    MEM32(esi + 0x18) = eax;
    MEM32(esi + 0x14) = eax;
    MEM32(esi + 0x10) = eax;
    fp_push(MEMF(edi)); /* fld float */
    PUSH32(esp, 0x000C3BFDu); sub_00174360(); /* call 0x00174360 */

loc_000C3BFD: ;
    MEM32(esp + 0x10) = eax;
    fp_push((double)SMEM32(esp + 0x10)); /* fild */
    MEMF(esi + 0x30) = (float)fp_top(); /* fst */
    MEMF(esi + 0x20) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 4)); /* fld float */
    PUSH32(esp, 0x000C3C13u); sub_00174360(); /* call 0x00174360 */

loc_000C3C13: ;
    MEM32(esp + 0x10) = eax;
    fp_push((double)SMEM32(esp + 0x10)); /* fild */
    MEMF(esi + 0x2C) = (float)fp_top(); /* fst */
    MEMF(esi + 0x24) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(ebx + 0x18)); /* fld float */
    fp_top() = fp_top() + MEMF(edi); /* fadd dword ptr [edi] */
    PUSH32(esp, 0x000C3C2Bu); sub_00174360(); /* call 0x00174360 */

loc_000C3C2B: ;
    MEM32(esp + 0x10) = eax;
    fp_push((double)SMEM32(esp + 0x10)); /* fild */
    MEMF(esi + 0x38) = (float)fp_top(); /* fst */
    MEMF(esi + 0x28) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(ebx + 0x1C)); /* fld float */
    fp_top() = fp_top() + MEMF(edi + 4); /* fadd dword ptr [edi + 4] */
    PUSH32(esp, 0x000C3C44u); sub_00174360(); /* call 0x00174360 */

loc_000C3C44: ;
    MEM32(esp + 0x10) = eax;
    fp_push((double)SMEM32(esp + 0x10)); /* fild */
    POP32(esp, ebx);
    POP32(esp, edi);
    MEMF(esi + 0x3C) = (float)fp_top(); /* fst */
    MEMF(esi + 0x34) = (float)fp_top(); fp_pop(); /* fstp */
    POP32(esp, esi);
    esp += 20; return; /* ret 16 */

loc_000C3C58: ;
    MEM16(esi + 0xA) = LO16(eax);
    eax = MEM32(esp + 0x10);
    MEM32(esi) = eax;
    ecx = MEM32(edi + 8);
    eax = 0xFF;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_A(_fa, _fb)) goto loc_000C3C71; /* ja: above (unsigned >) */

loc_000C3C6E: ;
    SET_LO16(eax, LO16(ecx));

loc_000C3C71: ;
    MEM16(esi + 8) = LO16(eax);
    ecx = MEM32(edi + 0xC);
    MEM32(esi + 0x10) = ecx;
    edx = MEM32(edi + 0x1C);
    MEM32(esi + 0x14) = edx;
    eax = MEM32(edi + 0x2C);
    MEM32(esi + 0x18) = eax;
    ecx = MEM32(edi + 0x3C);
    MEM32(esi + 0x1C) = ecx;
    fp_push(MEMF(edi)); /* fld float */
    PUSH32(esp, 0x000C3C94u); sub_00174360(); /* call 0x00174360 */

loc_000C3C94: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x20) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 4)); /* fld float */
    PUSH32(esp, 0x000C3CA7u); sub_00174360(); /* call 0x00174360 */

loc_000C3CA7: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x24) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x10)); /* fld float */
    PUSH32(esp, 0x000C3CBAu); sub_00174360(); /* call 0x00174360 */

loc_000C3CBA: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x28) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x14)); /* fld float */
    PUSH32(esp, 0x000C3CCDu); sub_00174360(); /* call 0x00174360 */

loc_000C3CCD: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x2C) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x20)); /* fld float */
    PUSH32(esp, 0x000C3CE0u); sub_00174360(); /* call 0x00174360 */

loc_000C3CE0: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x30) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x24)); /* fld float */
    PUSH32(esp, 0x000C3CF3u); sub_00174360(); /* call 0x00174360 */

loc_000C3CF3: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x34) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x30)); /* fld float */
    PUSH32(esp, 0x000C3D06u); sub_00174360(); /* call 0x00174360 */

loc_000C3D06: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x38) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x34)); /* fld float */
    PUSH32(esp, 0x000C3D19u); sub_00174360(); /* call 0x00174360 */

loc_000C3D19: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    POP32(esp, edi);
    MEMF(esi + 0x3C) = (float)fp_top(); fp_pop(); /* fstp */
    POP32(esp, esi);
    esp += 20; return; /* ret 16 */

loc_000C3D29: ;
    edx = MEM32(esp + 0x10);
    MEM16(esi + 0xA) = LO16(eax);
    MEM32(esi) = edx;
    ecx = MEM32(edi + 8);
    eax = 0xFF;
    _fa = (uint32_t)(ecx) & 0xFFFFFFFFu; _fb = (uint32_t)(eax) & 0xFFFFFFFFu;
    _fas = (int32_t)(int32_t)(_fa); _fbs = (int32_t)(int32_t)(_fb); /* cmp ecx, eax (32-bit) */
    if (CMP_A(_fa, _fb)) goto loc_000C3D42; /* ja: above (unsigned >) */

loc_000C3D3F: ;
    SET_LO16(eax, LO16(ecx));

loc_000C3D42: ;
    MEM16(esi + 8) = LO16(eax);
    eax = MEM32(edi + 0xC);
    MEM32(esi + 0x14) = eax;
    MEM32(esi + 0x10) = eax;
    eax = MEM32(edi + 0x1C);
    MEM32(esi + 0x1C) = eax;
    MEM32(esi + 0x18) = eax;
    fp_push(MEMF(edi)); /* fld float */
    PUSH32(esp, 0x000C3D5Fu); sub_00174360(); /* call 0x00174360 */

loc_000C3D5F: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x30) = (float)fp_top(); /* fst */
    MEMF(esi + 0x20) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 4)); /* fld float */
    PUSH32(esp, 0x000C3D75u); sub_00174360(); /* call 0x00174360 */

loc_000C3D75: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x2C) = (float)fp_top(); /* fst */
    MEMF(esi + 0x24) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x10)); /* fld float */
    PUSH32(esp, 0x000C3D8Bu); sub_00174360(); /* call 0x00174360 */

loc_000C3D8B: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    MEMF(esi + 0x38) = (float)fp_top(); /* fst */
    MEMF(esi + 0x28) = (float)fp_top(); fp_pop(); /* fstp */
    fp_push(MEMF(edi + 0x14)); /* fld float */
    PUSH32(esp, 0x000C3DA1u); sub_00174360(); /* call 0x00174360 */

loc_000C3DA1: ;
    MEM32(esp + 0xC) = eax;
    fp_push((double)SMEM32(esp + 0xC)); /* fild */
    POP32(esp, edi);
    MEMF(esi + 0x3C) = (float)fp_top(); /* fst */
    MEMF(esi + 0x34) = (float)fp_top(); fp_pop(); /* fstp */
    POP32(esp, esi);
    esp += 20; return; /* ret 16 */

    #undef fp_push
    #undef fp_pop
    #undef fp_top
    #undef fp_st
    #undef fp_st1
}

void gv_sprlog(uint32_t rec, const uint32_t chain[4], uint32_t spr, uint32_t kind);   /* mods/gv_title.c */
void gv_title_sprite(uint32_t rec, const uint32_t chain[4]);

void sub_000C3BA0(void)
{
    uint32_t rec = MEM32(esp + 4), spr = MEM32(esp + 8), kind = MEM32(esp + 16);
    uint32_t chain[4] = { 0, 0, 0, 0 };
    for (int i = 0, c = 0; i < 64 && c < 4; i++) {
        uint32_t v = MEM32(esp + 4 * i);
        if (v >= 0x00011000u && v < 0x0018FA20u)
            chain[c++] = v;
    }
    gv_sprite_fill_body();
    gv_hud_sprite(rec);
    gv_title_sprite(rec, chain);
    gv_sprlog(rec, chain, spr, kind);
}

/* The title menu's cursor helper (input object *0x233D60, vtable +0x68):
 * one more row for Mods (gv_title.c). */
/* GV_VOICELOG=1 (research): the game's own sound calls, with handles and
 * results, beside the APU voice events (mods/gv_sensor.c). The wrapper
 * (*0x233CA4, vtable 0x1D4478): +0x34 PlaySound3D sub_000C2F60(id, pos,
 * flag) -> handle; +0x18 StopSound sub_000C2B80(handle, fade). The engine
 * it drives (vtable 0x1EC168): +0x30 PlaySound sub_0010C340 -> instance
 * id; +0x3C stop sub_0010C420(handle); +0x40 fade-out sub_0010C4C0(handle,
 * frames*16) -> 0, or 0xFFFFFFF4 if no instance has that handle. */
static int gv_sndlog_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("GV_VOICELOG") != NULL;
    return on;
}
static void gv_snd_play3d(void)
{
    uint32_t ret = MEM32(esp), id = MEM32(esp + 4), obj = ecx;
    sub_000C2F60();
    fprintf(stderr, "[SND] play3d id %u from %06X obj %08X -> %08X\n", id, ret, obj, eax);
}
static void gv_snd_play(void)
{
    uint32_t ret = MEM32(esp);
    sub_0010C340();
    fprintf(stderr, "[SND] play from %06X -> %08X\n", ret, eax);
}
static void gv_snd_stop(void)
{
    uint32_t ret = MEM32(esp), h = MEM32(esp + 4), fade = MEM32(esp + 8);
    fprintf(stderr, "[SND] stop %08X fade %u from %06X\n", h, fade, ret);
    sub_000C2B80();
}
/* The instance a fade-out was asked of, watched for 3 s (gv_snd_watch). */
static uint32_t g_snd_watch, g_snd_watch_h;
static uint64_t g_snd_watch_until, g_snd_watch_next;

static void gv_snd_fade(void)
{
    uint32_t ret = MEM32(esp), h = MEM32(esp + 4), engine = ecx;
    sub_0010C4C0();
    fprintf(stderr, "[SND] fade %08X from %06X -> %08X\n", h, ret, eax);
    for (int i = 0; i < 64; i++) {
        uint32_t p = MEM32(engine + 0x6C + 4u * (uint32_t)i);
        if (p && MEM32(p + 0x6C) == h) {
            g_snd_watch = p;
            g_snd_watch_h = h;
            g_snd_watch_until = GetTickCount64() + 3000;
            g_snd_watch_next = 0;
            fprintf(stderr, "[SND] watching instance %08X (slot %d)\n", p, i);
            break;
        }
    }
}

/* Called often (from the voice event log): the watched instance's flags
 * (+0x68) and its fade object (+0xB4: +04 steps, +08, +0C direction,
 * +18 current, +1C start), every 100 ms. */
void gv_snd_watch(void)
{
    uint64_t now = GetTickCount64();
    uint32_t p = g_snd_watch, f;
    if (!p || now > g_snd_watch_until || now < g_snd_watch_next)
        return;
    g_snd_watch_next = now + 100;
    f = p + 0xB4;
    fprintf(stderr, "[SNDW] %08X h %08X id %08X flags %08X fade %08X %08X %08X %08X %08X cur %.3f start %.3f +20 %08X +24 %08X\n",
            p, g_snd_watch_h, MEM32(p + 0x6C), MEM32(p + 0x68), MEM32(f), MEM32(f + 4), MEM32(f + 8),
            MEM32(f + 0xC), MEM32(f + 0x10), MEMF(f + 0x18), MEMF(f + 0x1C), MEM32(f + 0x20), MEM32(f + 0x24));
}
static void gv_snd_hardstop(void)
{
    uint32_t ret = MEM32(esp), h = MEM32(esp + 4);
    sub_0010C420();
    fprintf(stderr, "[SND] hardstop %08X from %06X -> %08X\n", h, ret, eax);
}


/* GV_TASKLOG=1 (diagnostic): the game's task tree (root *0x24C2BC, list at
 * root+0x10; node +0 vtable, +4 next, +8 first child, +0C flags), walked on
 * every pad read. sub_00012970 updates a node unless flags & 0x3D and frees
 * it two passes after bit 0 (Kill, sub_0011E1C0) is set unless flags & 0xDC.
 * 0x08 = stopped (sub_0011E2B0), 0x20 = sub_0011E330, 0x80 latches 0x08.
 * Logs [TASK+] births, [TASK-] frees and [TASKF] flag changes, with the
 * parent's vtable, so a kill can be followed. GV_TASKLOG_ALL=1 logs every
 * vtable; otherwise vtables seen more than 400 times are left out. */
static int gv_tasklog_on(void)
{
    static int on = -1;
    if (on < 0)
        on = getenv("GV_TASKLOG") != NULL;
    return on;
}
#define GV_TASK_MAX 4096
typedef struct { uint32_t node, vt, flags, pvt, seen; } gv_task_rec;
static gv_task_rec g_task_tab[2][GV_TASK_MAX];
static uint32_t g_task_n[2], g_task_cur, g_task_gen;
static uint32_t g_task_vt_seen[512][2], g_task_vt_n;
static int gv_task_noisy(uint32_t vt)
{
    static int all = -1;
    uint32_t i;
    if (all < 0)
        all = getenv("GV_TASKLOG_ALL") != NULL;
    for (i = 0; i < g_task_vt_n; i++)
        if (g_task_vt_seen[i][0] == vt)
            return !all && ++g_task_vt_seen[i][1] > 400;
    if (g_task_vt_n < 512) {
        g_task_vt_seen[g_task_vt_n][0] = vt;
        g_task_vt_seen[g_task_vt_n++][1] = 1;
    }
    return 0;
}
static const gv_task_rec *gv_task_find(int t, uint32_t node)
{
    for (uint32_t i = 0; i < g_task_n[t]; i++)
        if (g_task_tab[t][i].node == node)
            return &g_task_tab[t][i];
    return NULL;
}
static void gv_task_walk(uint32_t head, int depth, uint32_t pvt, uint64_t ms)
{
    uint32_t node = MEM32(head), guard = 0;
    int t = g_task_cur;
    while (node && guard++ < 4000 && g_task_n[t] < GV_TASK_MAX) {
        gv_task_rec *r;
        const gv_task_rec *o;
        if (node < 0x10000 || node >= 0x04000000)
            return;
        r = &g_task_tab[t][g_task_n[t]++];
        r->node = node;
        r->vt = MEM32(node);
        r->flags = MEM32(node + 0xC);
        r->pvt = pvt;
        o = g_task_gen ? gv_task_find(t ^ 1, node) : NULL;
        if (g_task_gen && (!o || o->vt != r->vt)) {
            if (!gv_task_noisy(r->vt))
                fprintf(stderr, "[TASK+] %llu %08X vt %06X flags %X parent vt %06X depth %d\n",
                        (unsigned long long)ms, node, r->vt, r->flags, pvt, depth);
        } else if (o && o->flags != r->flags) {
            fprintf(stderr, "[TASKF] %llu %08X vt %06X flags %X -> %X parent vt %06X\n",
                    (unsigned long long)ms, node, r->vt, o->flags, r->flags, pvt);
        }
        if (MEM32(node + 8) && depth < 32)
            gv_task_walk(node + 8, depth + 1, r->vt, ms);
        node = MEM32(node + 4);
    }
}
static void gv_task_probe(void)
{
    static uint64_t next_sum;
    uint64_t now;
    uint32_t root;
    if (!gv_tasklog_on())
        return;
    root = MEM32(0x24C2BC);
    if (!root)
        return;
    now = GetTickCount64();
    /* Every 100 ms (each pad read was too slow on a full stage), or at once
     * for an F9 marker. */
    {
        static uint64_t next_walk;
        if (now < next_walk && !(GetAsyncKeyState(VK_F9) & 0x8000))
            return;
        next_walk = now + 100;
    }
    g_task_cur ^= 1;
    g_task_n[g_task_cur] = 0;
    gv_task_walk(root + 0x10, 0, 0, now);
    if (g_task_gen) {
        int t = g_task_cur;
        for (uint32_t i = 0; i < g_task_n[t ^ 1]; i++) {
            const gv_task_rec *o = &g_task_tab[t ^ 1][i];
            const gv_task_rec *r = gv_task_find(t, o->node);
            if ((!r || r->vt != o->vt) && !gv_task_noisy(o->vt))
                fprintf(stderr, "[TASK-] %llu %08X vt %06X flags %X parent vt %06X\n",
                        (unsigned long long)now, o->node, o->vt, o->flags, o->pvt);
        }
    }
    g_task_gen++;
    /* F9: a marker for a person playing the diagnostic build ("a stuck body
     * is in front of me now"): every node, and every sound slot in use with
     * its position. */
    {
        static int f9_down;
        int down = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (down && !f9_down) {
            static int marks;
            int t = g_task_cur;
            uint32_t w = MEM32(0x233CA4), eng = w ? MEM32(w + 4) : 0;
            {
                SYSTEMTIME lt;
                GetLocalTime(&lt);
                fprintf(stderr, "[MARK] %d ms=%llu %02u:%02u:%02u.%03u nodes %u\n", ++marks,
                        (unsigned long long)now, lt.wHour, lt.wMinute, lt.wSecond, lt.wMilliseconds,
                        g_task_n[t]);
            }
            for (uint32_t i = 0; i < g_task_n[t]; i++)
                fprintf(stderr, "[MARKN] %08X vt %06X flags %X parent vt %06X\n", g_task_tab[t][i].node,
                        g_task_tab[t][i].vt, g_task_tab[t][i].flags, g_task_tab[t][i].pvt);
            for (uint32_t i = 0; eng && i < 64; i++) {
                uint32_t q = MEM32(eng + 0x6C + 4 * i);
                if (q && (MEM32(q + 0x68) & 1))
                    fprintf(stderr, "[MARKS] slot %u h %X bank %u index %u flags %X pos %.1f %.1f %.1f\n", i,
                            MEM32(q + 0x6C), MEM32(q + 0x70), MEM32(q + 0x74), MEM32(q + 0x68),
                            MEMF(q + 0x78), MEMF(q + 0x7C), MEMF(q + 0x80));
            }
            fflush(stderr);
        }
        f9_down = down;
    }
    if (now >= next_sum) {
        /* Sound engine (*(*0x233CA4 + 4)) instance slots +0x6C[64]: flags
         * +0x68 (bit 0 in use), bank +0x70, index +0x74, handle +0x6C. */
        uint32_t w = MEM32(0x233CA4), eng = w ? MEM32(w + 4) : 0, used = 0;
        char idx[512];
        int len = 0;
        idx[0] = 0;
        for (uint32_t i = 0; eng && i < 64; i++) {
            uint32_t p = MEM32(eng + 0x6C + 4 * i);
            if (p && (MEM32(p + 0x68) & 1)) {
                used++;
                if (len < 480)
                    len += snprintf(idx + len, sizeof(idx) - len, " %u:%u/%X", MEM32(p + 0x70), MEM32(p + 0x74), MEM32(p + 0x68));
            }
        }
        next_sum = now + 5000;
        fprintf(stderr, "[TASK] ms=%llu nodes %u sound slots in use %u:%s\n", (unsigned long long)now,
                g_task_n[g_task_cur], used, idx);
    }
}

int gv_title_cursor(uint32_t ret);
void gv_title_cursor_done(uint32_t obj, uint32_t title_cursor);
static void gv_title_cursor_helper(void)
{
    uint32_t cur = MEM32(esp + 4), obj = ecx;
    int pages = gv_title_cursor(MEM32(esp));
    sub_000153B0();
    if (pages)
        gv_title_cursor_done(obj, cur);
}

/* The title's input checks (the same object's vtable +0x00, +0x5C decide,
 * +0x64 cancel), answered for the Mods pages while they are open. */
int gv_title_query_idle(void);
void gv_title_query_done(uint32_t ret, int cancel);
static void gv_title_in_idle(void)
{
    if (!gv_title_query_idle())
        sub_000146D0();
}
static void gv_title_in_decide(void)
{
    uint32_t ret = MEM32(esp);
    sub_00014420();
    gv_title_query_done(ret, 0);
}
static void gv_title_in_cancel(void)
{
    uint32_t ret = MEM32(esp);
    sub_00014480();
    gv_title_query_done(ret, 1);
}

/* The title menu's draw, replaced: all rows shown, Mods last (gv_title.c). */
void gv_title_draw(void);
void sub_00136D10(void)
{
    gv_title_draw();
}

recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /* sub_00140120/sub_00140160 (the CRI lock wrappers above) are NOT
     * listed: CRI registers the pair as callbacks (sub_001403C0 passes them
     * to sub_00145A10/sub_00145A30), so every call is indirect, and the
     * wrappers have only ever run when listed here. r130 listed them: the
     * main thread then timed out on the host lock every few seconds (the
     * holder blocks inside), entered anyway, and crashed dividing by a
     * half-built ADX handle's zero size (sub_00144040). Unlisted, r104-r129
     * ran without a CRI crash; 0x141950 below covers the original one. */
    if (xbox_va == 0x00141950u) return sub_00141950;
    /* Also reached through pointers (sub_0019DD00 at least). */
    if (xbox_va == 0x0019DB00u) return sub_0019DB00;
    if (xbox_va == 0x0019DC90u) return sub_0019DC90;
    if (xbox_va == 0x0019DD00u) return sub_0019DD00;
    if (xbox_va == 0x001A0AF0u) return sub_001A0AF0;
    if (xbox_va == 0x00140200u) return sub_00140200;
    if (xbox_va == 0x00174A90u)
        return sub_00174A90;
    if (xbox_va == 0x001AE23Du) return sub_001AE23D;
    if (xbox_va == 0x001AE25Fu) return sub_001AE25F;
    if (xbox_va == 0x001B47DFu) return sub_001B47DF;
    if (xbox_va == 0x001B4854u) return sub_001B4854;
    if (xbox_va == 0x001B4860u) return sub_001B4860;
    if (xbox_va == 0x001B4A52u) return sub_001B4A52;
    if (xbox_va == 0x001B4AC3u) return sub_001B4AC3;
    if (xbox_va == 0x001B4AFBu) return sub_001B4AFB;
    if (xbox_va == 0x0016A2C0u) return gv_getdevicestate;
    /* Pause menu "Mods" item (src/mods/gv_mods.c). */
    if (xbox_va == 0x0003A410u) return gv_pause_menu;
    if (xbox_va == 0x00015680u) return gv_menu_cursor;
    if (xbox_va == 0x00136D10u) return sub_00136D10;
    if (xbox_va == 0x000153B0u) return gv_title_cursor_helper;
    if (gv_sndlog_on()) {
        if (xbox_va == 0x000C2F60u) return gv_snd_play3d;
        if (xbox_va == 0x0010C340u) return gv_snd_play;
        if (xbox_va == 0x000C2B80u) return gv_snd_stop;
        if (xbox_va == 0x0010C4C0u) return gv_snd_fade;
        if (xbox_va == 0x0010C420u) return gv_snd_hardstop;
    }
    if (xbox_va == 0x000146D0u) return gv_title_in_idle;
    if (xbox_va == 0x00014420u) return gv_title_in_decide;
    if (xbox_va == 0x00014480u) return gv_title_in_cancel;
    /* Engine SetTransform wrapper (widescreen, src/mods/gv_mods.c). */
    if (xbox_va == 0x00154CA0u) return gv_set_transform;
    /* Camera projection builder, defined outright above: the regenerated
     * code reaches it through this lookup from two of its three callers
     * (the excluded function is not in the dispatch table). */
    if (xbox_va == 0x00154740u) return sub_00154740;
    /* View cone, defined outright above (same reason). */
    if (xbox_va == 0x00154310u) return sub_00154310;
    /* HUD object update (vtable only): Hide HUD. */
    if (xbox_va == 0x0003F1E0u) return gv_hud_update;
    /* Sprite record filler, defined outright above: HUD Size. */
    if (xbox_va == 0x000C3BA0u) return sub_000C3BA0;
    return (recomp_func_t)0;
}

/* A failed indirect call is logged per call site (the guest return address
 * the caller pushed, at [esp]): the first 3 calls from a site in full, then
 * a count every 1000. The full flood (17 lines a call) made a Windows test PC
 * session with tens of thousands of null calls unplayable. */
void recomp_icall_fail_log(uint32_t va)
{
    static uint32_t site_va[64], site_n[64], nsites;
    static uint64_t total;
    uint32_t ret = MEM32(g_esp), i;
    total++;
    for (i = 0; i < nsites; i++)
        if (site_va[i] == ret) break;
    if (i == nsites && nsites < 64) {
        site_va[nsites] = ret;
        site_n[nsites++] = 0;
    }
    if (i < 64) {
        uint32_t n = ++site_n[i];
        if (n > 3) {
            if (n % 1000 == 0)
                fprintf(stderr, "[ICALL] site %08X: %u failed calls (all sites %llu)\n",
                        ret, n, (unsigned long long)total);
            return;
        }
    }
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X from guest %08X (call %u from this site; total calls: %llu)\n",
            va, ret, i < 64 ? site_n[i] : 0, (unsigned long long)g_icall_count);
    fprintf(stderr, "  guest eax=%08X ebx=%08X ecx=%08X edx=%08X esi=%08X edi=%08X esp=%08X ebp=%08X\n",
            g_eax, g_ebx, g_ecx, g_edx, g_esi, g_edi, g_esp, g_ebp);
    fprintf(stderr, "  guest stack:");
    for (int k = 0; k < 24; k++)
        fprintf(stderr, " %08X", MEM32(g_esp + k * 4));
    fprintf(stderr, "\n  recent:");
    for (int k = 0; k < 16; k++)
        fprintf(stderr, " %08X", g_icall_trace[(g_icall_trace_idx - 16 + k) & 15]);
    {
        const uint32_t regs[4] = { g_ecx, g_esi, g_edi, g_eax };
        static const char *const nm[4] = { "ecx", "esi", "edi", "eax" };
        for (int k = 0; k < 4; k++) {
            uint32_t o = regs[k];
            if (o >= 0x10000u && o < 0x04000000u) {
                fprintf(stderr, "\n  [%s %08X]:", nm[k], o);
                for (int j = 0; j < 12; j++)
                    fprintf(stderr, " %08X", MEM32(o + j * 4));
            }
        }
    }
    fprintf(stderr, "\n");
    fflush(stderr);
}

/* Label counter for diagnostic builds: tools/instrument-labels.py inserts
 * gv_lbl(<va>) after every label of chosen generated functions (regenerate.sh
 * discards it). GV_LBL=1 prints per-label hit counts every 2^18 calls, which
 * shows the branch a function takes; compare with xemu gdb breakpoints on the
 * same addresses. */
void gv_lbl(uint32_t va)
{
    static int enabled = -1;
    static struct { uint32_t va; uint64_t n; } slots[512];
    static uint64_t calls;
    if (enabled < 0)
        enabled = getenv("GV_LBL") != NULL;
    if (!enabled)
        return;
    for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        if (slots[i].n == 0 || slots[i].va == va) {
            slots[i].va = va;
            slots[i].n++;
            break;
        }
    }
    if ((++calls & 0x3FFFFu) == 0) {
        fprintf(stderr, "[GVLBL] after %llu\n", (unsigned long long)calls);
        for (size_t i = 0; i < sizeof(slots) / sizeof(slots[0]) && slots[i].n; i++)
            fprintf(stderr, "[GVLBL] 0x%08X n=%llu\n", slots[i].va,
                    (unsigned long long)slots[i].n);
        fflush(stderr);
    }
}

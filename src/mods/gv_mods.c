/* Gun Valkyrie gameplay mods: modern movement and camera (see gv_mods.h).
 *
 * How the original controls work (Ghidra decompilation of the retail XBE,
 * checked against per-frame dumps of the player in r179/r181):
 *   - sub_00023760, once per player tick, copies the sticks from an input
 *     source into the player object: +0x4F4/+0x4F8 left X/Y, +0x4FC/+0x500
 *     right X/Y, each -1..1 and built from two half axes (source +0x20/+0x24
 *     left X, +0x18/+0x1C left Y, +0x58/+0x54 right X, +0x4C/+0x50 right Y).
 *     The live pad source is the input manager's (*0x233CA0) + 0x4C0;
 *     a recorded one (attract demo, +0x550 set) is used instead otherwise.
 *     Left Y is negative for forward. It also derives an 8-way direction
 *     code, hold counters and edges from them, which is why the sticks are
 *     rewritten in the source before it runs and restored when it returns.
 *   - Left stick X turns the body: entity (+0x08) +0x44 is the body yaw,
 *     +0x54 a copy the turn code moves with it, in 1/65536 turns, with
 *     forward = (sin, cos).
 *   - sub_0001E4D0 sets the look from the right stick's position, not its
 *     rate: look yaw +0x84 (copy +0x94) = body yaw + up to ~40 degrees,
 *     look pitch +0x80 (copy +0x90) from -15063 to 14063, resting at -500.
 *     Let go and it is back on the body: the auto-centre. The camera and the
 *     aim follow the look, so free look overrides it when that returns. */
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RECOMP_GENERATED_CODE
#include "recomp/gen/recomp_funcs.h"
#include "gv_mods.h"

void gv_watch_arm_read(void);   /* main.c, GV_WATCHR */
void gv_sensor_tick(uint32_t player);   /* gv_sensor.c, GV_SENSOR */
void gv_sensor_idle(void);

#define GV_FN_PLAYER_INPUT   0x00023760u   /* fastcall, ecx = player */
#define GV_FN_PLAYER_LOOK    0x0001E4D0u   /* fastcall, ecx = player */

#define GV_INPUT_MANAGER     0x00233CA0u   /* pointer; live sticks at +0x4C0 */
#define GV_LIVE_SOURCE       0x4C0u

#define PL_ENTITY            0x008u
#define PL_REPLAY_SOURCE     0x550u
#define EN_INPUT_LOCK        0x174u        /* inputs zeroed while counting */
#define EN_STICK_LOCK        0x178u        /* sticks zeroed while counting */
#define EN_PLAYER_SLOT       0x18Cu
#define EN_BODY_YAW          0x044u
#define EN_BODY_YAW_B        0x054u
#define EN_LOOK_PITCH        0x080u
#define EN_LOOK_YAW          0x084u
#define EN_LOOK_PITCH_B      0x090u
#define EN_LOOK_YAW_B        0x094u

#define SRC_LEFT_Y_NEG       0x18u
#define SRC_LEFT_Y_POS       0x1Cu
#define SRC_LEFT_X_NEG       0x20u
#define SRC_LEFT_X_POS       0x24u
#define SRC_RIGHT_Y_NEG      0x4Cu
#define SRC_RIGHT_Y_POS      0x50u
#define SRC_RIGHT_X_POS      0x54u
#define SRC_RIGHT_X_NEG      0x58u

#define PITCH_MIN            (-15063)
#define PITCH_MAX            14063
#define ANGLE_UNITS_PER_DEG  (65536.0f / 360.0f)
#define TICK_SECONDS         (1.0f / 60.0f)
#define STICK_DEAD_ZONE      0.2f

GvModSettings g_gv_mods = {
    0, 0, 0, 0,
    180.0f,    /* look_yaw_speed */
    120.0f,    /* look_pitch_speed */
    900.0f,    /* turn_speed */
    40.0f,     /* back_cone */
    1,         /* pause_menu */
};

/* Camera owned by free look, in the game's angle units. */
static struct {
    uint32_t entity;      /* the entity it was taken from; 0 = take it again */
    int32_t  yaw;
    int32_t  pitch;
} g_cam;

/* The live source's stick words while sub_00023760 runs, restored after. */
static struct {
    uint32_t source;
    uint32_t words[8];
} g_saved;

static uint32_t g_look_player;

static int g_mm_trace;   /* GV_MOD_TRACE=1, see mm_trace() */
/* Display > Field of View: horizontal degrees at 4:3, 0 = the game's own. */
#define FOV_MIN         60
#define FOV_MAX         100
#define FOV_STEP        5
#define FOV_GAME        90          /* the attract demo's; play is about 75 */
/* Display > HUD Size: percent. */
#define HUD_SIZE_MIN    50
#define HUD_SIZE_STEP   5
static int hud_size_pct(void);
/* Enhancements > Resolution: lines drawn (the title's 480 times the toolkit's
 * render scale, which may be fractional). The saved choice sets
 * XBOXRECOMP_RENDER_SCALE before the D3D device is made (gv_mods_startup);
 * a change on the page goes to d3d8_RequestRenderScale and takes effect
 * between two frames (the toolkit drops its render targets and resizes the
 * swap chain at the next frame's first bind). */
void d3d8_RequestRenderScale(float scale);   /* toolkit, nv2a-irq-and-vertex-perf.patch */
static const int k_res_lines[] = { 480, 720, 960, 1080, 1440, 2160 };
static const char *const k_res_names[] = { "Original", "720p", "960p", "1080p", "1440p", "4K" };
#define RES_COUNT ((int)(sizeof(k_res_lines) / sizeof(k_res_lines[0])))
static int g_res_active = 480;          /* lines in effect this launch */
static int res_index(int lines)
{
    for (int i = 0; i < RES_COUNT; i++)
        if (k_res_lines[i] == lines)
            return i;
    return 0;
}
static int game_fov_deg(void);
static uint64_t g_play_ms;        /* last live player tick (input_enter) */
static uint64_t g_pause_ms;       /* last pause-menu frame (gv_pause_menu) */
static uint64_t g_flip_until_ms;  /* a bumper flip is being played until then */
static uint64_t g_dpad_log_ms;    /* a D-pad change in play to report */
static int g_mm_snap;     /* GV_MOD_SNAP=1, see mm_snapshot() */
static float g_last_forward;

/* Turn and Run (GV_MOVE_TURN_RUN, see input_enter).
 * The input manager also turns the stick into direction bits (+0x290 held,
 * +0x2A4 pressed, +0x2B8 released; 0x40 up, 0x80 down, 0x100 left, 0x200
 * right), which sub_00021A50 copies to the player (+0x4E0/+0x4E4/+0x4E8) and
 * the movement code reads. With only the analog sticks rewritten, a stick
 * held left still said "left": the entity went to its turn-in-place state
 * (+0x154 = 6, animation +0x228 = 9/8, exactly as the original controls'
 * turn) and never ran, and a flip's left/right presses set off a boost
 * (r201 snapshots). The bits now say what the rewritten stick says. */
#define MGR_DIR_HELD     0x290u
#define MGR_DIR_PRESSED  0x2A4u
#define MGR_DIR_RELEASED 0x2B8u
#define PL_DIR_HELD      0x4E0u  /* last tick's held bits until sub_00021A50 runs */
#define DIR_BITS         0x3C0u
#define DIR_UP           0x040u
#define DIR_DOWN         0x080u
#define DIR_PUSH_MIN     0.35f   /* push that counts as a held direction */
#define RUN_ALONG_MIN    0.3f    /* velocity along the body that counts as running */
#define STOPPED_SPEED    0.05f
#define TURN_PUSH_MIN    0.5f    /* push kept through a turn while running */
#define FLIP_DIFF        0x5555  /* 120 degrees: past this, turn past the camera */
#define LEG_TWIST_MAX_DEG 40.0f  /* Aim and Run: the game's own torso twist limit */
static int g_mm_recover;         /* letting a backwards run stop before restarting */

static float mm_speed(uint32_t e)
{
    return sqrtf(MEMF(e + 0x10) * MEMF(e + 0x10) + MEMF(e + 0x18) * MEMF(e + 0x18));
}

/* Entity velocity (+0x10/+0x18) along the body's facing (sin, cos). */
static float mm_along(uint32_t e)
{
    float th = (float)(MEM32(e + EN_BODY_YAW) & 0xFFFFu) * (6.28318531f / 65536.0f);
    return MEMF(e + 0x10) * sinf(th) + MEMF(e + 0x18) * cosf(th);
}

static const uint32_t k_stick_words[8] = {
    SRC_LEFT_Y_NEG, SRC_LEFT_Y_POS, SRC_LEFT_X_NEG, SRC_LEFT_X_POS,
    SRC_RIGHT_Y_NEG, SRC_RIGHT_Y_POS, SRC_RIGHT_X_POS, SRC_RIGHT_X_NEG,
};

static const char *const k_move_style_names[GV_MOVE_STYLES] = {
    "Original",
    "Turn and Run",
    "Aim and Run",
    "Strafe",
};

static int env_flag(const char *name)
{
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0;
}

/* GV_MOD_MOVE: a style number (GV_MOVE_*); 1 was "modern movement on". */
static int env_style(const char *name)
{
    const char *v = getenv(name);
    int style = v && *v ? atoi(v) : GV_MOVE_ORIGINAL;
    return style > GV_MOVE_ORIGINAL && style < GV_MOVE_STYLES ? style : GV_MOVE_ORIGINAL;
}

static float env_float(const char *name, float fallback)
{
    const char *v = getenv(name);
    return v && *v ? (float)atof(v) : fallback;
}

void nv2a_set_frame_divider(int n);   /* toolkit, frame-divider.patch */

static int env_has(const char *name)
{
    const char *v = getenv(name);
    return v && *v;
}

/* ── Saved choices ─────────────────────────────────────────────────────
 * The Mods page's choices, and the tuning values it has no row for, live in
 * gv_mods.ini in the save folder the kernel uses (xbox_path_init with no
 * save_dir): XBOXRECOMP_SAVE_DIR, else %LOCALAPPDATA%\xboxrecomp. Read at
 * startup over the defaults; a GV_MOD_* setting in the environment then
 * wins for that launch. Every change on the page rewrites the file (a
 * temporary file moved over it). Plain key=value text, '#' starts a comment. */
static WCHAR g_mods_path[MAX_PATH];
static int g_mods_loaded;

static int mods_path(void)
{
    WCHAR dir[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"XBOXRECOMP_SAVE_DIR", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        n = GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH);
        if (n == 0 || n >= MAX_PATH - 16)
            return 0;
        wcscat_s(dir, MAX_PATH, L"\\xboxrecomp");
    }
    n = (DWORD)wcslen(dir);
    if (n && dir[n - 1] == L'\\')
        dir[n - 1] = 0;
    CreateDirectoryW(dir, NULL);   /* the kernel makes it too; exists is fine */
    return swprintf_s(g_mods_path, MAX_PATH, L"%ls\\gv_mods.ini", dir) > 0;
}

static char *trim(char *t)
{
    char *e;
    while (*t == ' ' || *t == '\t') t++;
    e = t + strlen(t);
    while (e > t && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) e--;
    *e = 0;
    return t;
}

static void mods_set(const char *k, const char *v)
{
    if (!strcmp(k, "move")) {
        int m = atoi(v);
        g_gv_mods.move_style = m > GV_MOVE_ORIGINAL && m < GV_MOVE_STYLES ? m : GV_MOVE_ORIGINAL;
    } else if (!strcmp(k, "free_look")) g_gv_mods.free_look = atoi(v) != 0;
    else if (!strcmp(k, "look_y")) g_gv_mods.look_y_normal = !strcmp(v, "normal");
    else if (!strcmp(k, "look_x_invert")) g_gv_mods.look_x_invert = atoi(v) != 0;
    else if (!strcmp(k, "bumper_flips")) g_gv_mods.bumper_flips = atoi(v) != 0;
    else if (!strcmp(k, "dpad_swap")) g_gv_mods.dpad_swap = atoi(v) != 0;
    else if (!strcmp(k, "frame_rate")) g_gv_mods.frame_rate_30 = atoi(v) == 30;
    else if (!strcmp(k, "aspect")) g_gv_mods.wide = !strcmp(v, "16:9");
    else if (!strcmp(k, "fov")) g_gv_mods.fov = atoi(v);
    else if (!strcmp(k, "hud")) g_gv_mods.hud_hidden = !strcmp(v, "hide");
    else if (!strcmp(k, "hud_size")) g_gv_mods.hud_size = atoi(v);
    else if (!strcmp(k, "resolution")) g_gv_mods.resolution = atoi(v);
    else if (!strcmp(k, "look_speed")) g_gv_mods.look_yaw_speed = (float)atof(v);
    else if (!strcmp(k, "pitch_speed")) g_gv_mods.look_pitch_speed = (float)atof(v);
    else if (!strcmp(k, "turn_speed")) g_gv_mods.turn_speed = (float)atof(v);
    else if (!strcmp(k, "back_cone")) g_gv_mods.back_cone = (float)atof(v);
}

static void mods_load(void)
{
    FILE *f;
    char line[256];
    if (!g_mods_path[0] || !(f = _wfopen(g_mods_path, L"r")))
        return;
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#'), *eq;
        if (hash)
            *hash = 0;
        if (!(eq = strchr(line, '=')))
            continue;
        *eq = 0;
        mods_set(trim(line), trim(eq + 1));
    }
    fclose(f);
    g_mods_loaded = 1;
}

static void mods_save(void)
{
    WCHAR tmp[MAX_PATH];
    FILE *f;
    if (!g_mods_path[0] || swprintf_s(tmp, MAX_PATH, L"%ls.tmp", g_mods_path) <= 0)
        return;
    if (!(f = _wfopen(tmp, L"w"))) {
        fprintf(stderr, "[MODS] cannot write %ls\n", tmp);
        return;
    }
    fprintf(f, "# Gun Valkyrie mods. The pause menu's Mods page rewrites this file;\n"
               "# a GV_MOD_* environment setting overrides a line for one launch.\n");
    fprintf(f, "# move:");
    for (int i = 0; i < GV_MOVE_STYLES; i++)
        fprintf(f, "%s %d %s", i ? "," : "", i, k_move_style_names[i]);
    fprintf(f, "\nmove=%d\n", g_gv_mods.move_style);
    fprintf(f, "free_look=%d\n", g_gv_mods.free_look);
    fprintf(f, "look_y=%s\n", g_gv_mods.look_y_normal ? "normal" : "inverted");
    fprintf(f, "look_x_invert=%d\n", g_gv_mods.look_x_invert);
    fprintf(f, "bumper_flips=%d\n", g_gv_mods.bumper_flips);
    fprintf(f, "dpad_swap=%d      # 1: D-pad up opens the map, down the timer\n", g_gv_mods.dpad_swap);
    fprintf(f, "frame_rate=%d     # 60, or 30: every other frame shown, game speed unchanged\n",
            g_gv_mods.frame_rate_30 ? 30 : 60);
    fprintf(f, "aspect=%s       # 4:3, or 16:9: a wider view (not a stretch)\n", g_gv_mods.wide ? "16:9" : "4:3");
    fprintf(f, "fov=%d            # horizontal field of view at 4:3, 60-100 (0: the game's own, about 75 in play)\n",
            g_gv_mods.fov);
    fprintf(f, "hud=%s         # show, or hide: no gauges, radar or counters\n", g_gv_mods.hud_hidden ? "hide" : "show");
    fprintf(f, "hud_size=%d     # percent, 50-100: smaller HUD pieces, each kept at its corner or edge\n",
            hud_size_pct());
    fprintf(f, "resolution=%d  # lines drawn: 480 (the game's), 720, 960, 1080, 1440 or 2160 (4K)\n",
            k_res_lines[res_index(g_gv_mods.resolution)]);
    fprintf(f, "look_speed=%g    # degrees per second at full stick\n", g_gv_mods.look_yaw_speed);
    fprintf(f, "pitch_speed=%g\n", g_gv_mods.look_pitch_speed);
    fprintf(f, "turn_speed=%g    # Turn and Run / Strafe body turn, degrees per second\n", g_gv_mods.turn_speed);
    fprintf(f, "back_cone=%g      # Turn and Run: backpedal within this many degrees of straight back\n",
            g_gv_mods.back_cone);
    if (fclose(f) != 0 || !MoveFileExW(tmp, g_mods_path, MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "[MODS] cannot replace %ls (%lu)\n", g_mods_path, GetLastError());
        DeleteFileW(tmp);
        return;
    }
    fprintf(stderr, "[MODS] saved %ls\n", g_mods_path);
}

void gv_mods_init(void)
{
    const char *y = getenv("GV_MOD_LOOK_Y");
    if (mods_path())
        mods_load();
    if (env_has("GV_MOD_MOVE"))
        g_gv_mods.move_style = env_style("GV_MOD_MOVE");
    if (env_has("GV_MOD_FREELOOK"))
        g_gv_mods.free_look = env_flag("GV_MOD_FREELOOK");
    if (env_has("GV_MOD_LOOK_Y"))
        g_gv_mods.look_y_normal = strcmp(y, "normal") == 0;
    if (env_has("GV_MOD_LOOK_X_INVERT"))
        g_gv_mods.look_x_invert = env_flag("GV_MOD_LOOK_X_INVERT");
    g_gv_mods.look_yaw_speed = env_float("GV_MOD_LOOK_SPEED", g_gv_mods.look_yaw_speed);
    g_gv_mods.look_pitch_speed = env_float("GV_MOD_PITCH_SPEED", g_gv_mods.look_pitch_speed);
    g_gv_mods.turn_speed = env_float("GV_MOD_TURN_SPEED", g_gv_mods.turn_speed);
    g_gv_mods.back_cone = env_float("GV_MOD_BACK_CONE", g_gv_mods.back_cone);
    {
        const char *m = getenv("GV_MOD_MENU");
        g_gv_mods.pause_menu = !(m && strcmp(m, "0") == 0);
    }
    if (env_has("GV_MOD_BUMPER_FLIPS"))
        g_gv_mods.bumper_flips = env_flag("GV_MOD_BUMPER_FLIPS");
    if (env_has("GV_MOD_DPAD_SWAP"))
        g_gv_mods.dpad_swap = env_flag("GV_MOD_DPAD_SWAP");
    if (env_has("GV_MOD_FRAME_RATE"))
        g_gv_mods.frame_rate_30 = atoi(getenv("GV_MOD_FRAME_RATE")) == 30;
    if (env_has("GV_MOD_ASPECT"))
        g_gv_mods.wide = !strcmp(getenv("GV_MOD_ASPECT"), "16:9");
    if (env_has("GV_MOD_FOV"))
        g_gv_mods.fov = atoi(getenv("GV_MOD_FOV"));
    if (g_gv_mods.fov && (g_gv_mods.fov < FOV_MIN || g_gv_mods.fov > FOV_MAX))
        g_gv_mods.fov = 0;
    if (env_has("GV_MOD_HUD"))
        g_gv_mods.hud_hidden = !strcmp(getenv("GV_MOD_HUD"), "hide");
    if (env_has("GV_MOD_HUD_SIZE"))
        g_gv_mods.hud_size = atoi(getenv("GV_MOD_HUD_SIZE"));
    if (g_gv_mods.hud_size < HUD_SIZE_MIN || g_gv_mods.hud_size > 100)
        g_gv_mods.hud_size = 100;
    g_mm_trace = env_flag("GV_MOD_TRACE");
    g_mm_snap = env_flag("GV_MOD_SNAP");
    fprintf(stderr, "[MODS] settings %ls (%s)\n", g_mods_path[0] ? g_mods_path : L"-",
            g_mods_loaded ? "loaded" : "not there yet: defaults");
    fprintf(stderr, "[MODS] move=%s freelook=%d look_y=%s look_x_invert=%d "
            "look %.0f/%.0f deg/s turn %.0f deg/s back cone %.0f deg menu=%d bumper_flips=%d dpad_swap=%d "
            "frame_rate=%d aspect=%s fov=%d hud=%s hud_size=%d\n",
            k_move_style_names[g_gv_mods.move_style], g_gv_mods.free_look,
            g_gv_mods.look_y_normal ? "normal" : "game", g_gv_mods.look_x_invert,
            g_gv_mods.look_yaw_speed, g_gv_mods.look_pitch_speed, g_gv_mods.turn_speed,
            g_gv_mods.back_cone, g_gv_mods.pause_menu, g_gv_mods.bumper_flips, g_gv_mods.dpad_swap,
            g_gv_mods.frame_rate_30 ? 30 : 60, g_gv_mods.wide ? "16:9" : "4:3", g_gv_mods.fov,
            g_gv_mods.hud_hidden ? "hide" : "show", hud_size_pct());
    nv2a_set_frame_divider(g_gv_mods.frame_rate_30 ? 2 : 1);
}

static int guest_ptr(uint32_t p)
{
    return p >= 0x00010000u && p < 0x04000000u;
}

void gv_aspect_changed(int wide);   /* src/main.c */

static int free_look_on(void)
{
    return g_gv_mods.move_style != GV_MOVE_ORIGINAL || g_gv_mods.free_look;
}

/* The player's entity when its sticks come from the live pad and are not
 * locked; 0 otherwise (attract demo, scripted control, menus). */
static uint32_t live_entity(uint32_t player)
{
    uint32_t e;
    if (!guest_ptr(player) || !guest_ptr(e = MEM32(player + PL_ENTITY)))
        return 0;
    if (MEM32(player + PL_REPLAY_SOURCE) != 0 && MEM32(e + EN_PLAYER_SLOT) == 0)
        return 0;
    if (MEM32(e + EN_INPUT_LOCK) != 0 || MEM32(e + EN_STICK_LOCK) != 0)
        return 0;
    return e;
}

static float axis(uint32_t src, uint32_t pos, uint32_t neg)
{
    return MEMF(src + pos) - MEMF(src + neg);
}

static void set_axis(uint32_t src, uint32_t pos, uint32_t neg, float v)
{
    MEMF(src + pos) = v > 0.0f ? v : 0.0f;
    MEMF(src + neg) = v < 0.0f ? -v : 0.0f;
}

static int16_t angle_diff(int32_t a, int32_t b)
{
    return (int16_t)(uint16_t)(uint32_t)(a - b);
}

static void turn_body(uint32_t e, int32_t delta)
{
    MEM32(e + EN_BODY_YAW) = MEM32(e + EN_BODY_YAW) + (uint32_t)delta;
    MEM32(e + EN_BODY_YAW_B) = MEM32(e + EN_BODY_YAW_B) + (uint32_t)delta;
}

/* GV_MOD_TRACE=1: one [MMOVE] line per player tick while modern movement
 * runs: the raw stick and its angle from the camera, the heading asked for,
 * the body yaw before > after this tick's turn, the forward push handed to
 * the game, and the motion the game produced on the previous tick: entity
 * velocity (+0x10/+0x18) as along/side of the new facing, the player's twin
 * (+0x5D0/+0x5D8) and the position (+0xD0/+0xD8). Degrees; ms is
 * GetTickCount64, as in [INPUT TRACE]. */
static float deg16(int32_t a)
{
    return (float)(int16_t)(uint16_t)(uint32_t)a * (180.0f / 32768.0f);
}

static void mm_trace(uint32_t player, uint32_t e, float lx, float ly, int active,
                     float stick, int32_t heading, int32_t body_before, int back,
                     float forward)
{
    int32_t body = (int32_t)MEM32(e + EN_BODY_YAW);
    float th = (float)(body & 0xFFFF) * (6.28318531f / 65536.0f);
    float vx = MEMF(e + 0x10), vz = MEMF(e + 0x18);
    float along = vx * sinf(th) + vz * cosf(th);
    float side = vx * cosf(th) - vz * sinf(th);
    char ang[48];
    if (active)
        snprintf(ang, sizeof(ang), "ang=%.0f head=%.0f", stick * (180.0f / 3.14159265f),
                 deg16(heading));
    else
        snprintf(ang, sizeof(ang), "ang=- head=-");
    fprintf(stderr, "[MMOVE] ms=%llu stick=%.2f,%.2f %s cam=%.0f body=%.0f>%.0f "
            "fwd=%.2f back=%d rec=%d along=%.2f side=%.2f v=%.2f,%.2f pv=%.2f,%.2f pos=%.1f,%.1f b54=%.0f y=%.1f\n",
            (unsigned long long)GetTickCount64(), lx, ly, ang, deg16(g_cam.yaw),
            deg16(body_before), deg16(body), forward, back, g_mm_recover, along, side, vx, vz,
            MEMF(player + 0x5D0), MEMF(player + 0x5D8), MEMF(e + 0xD0), MEMF(e + 0xD8),
            deg16((int32_t)MEM32(e + EN_BODY_YAW_B)), MEMF(player + 0x5D4));
}

/* GV_MOD_SNAP=1: every live player tick, append to gv_mmsnap.bin a 64-byte
 * header (magic "MMSN", GetTickCount64 ms, the raw sticks before any mod
 * changes them, body and camera yaw, the forward push modern movement sent
 * last tick, the movement style) and then the entity (0x800 bytes) and
 * the player object (0x3000 bytes), as the previous tick left them. Records
 * in every mode, so the original controls can be compared. */
static void mm_snapshot(uint32_t player, uint32_t e, uint32_t src)
{
    static FILE *f;
    static unsigned n;
    struct {
        uint32_t magic; uint32_t tick; uint64_t ms;
        float lx, ly, rx, ry;
        uint32_t body, cam; float last_forward; uint32_t move_style;
        uint32_t player, entity, pad[2];
    } h;
    if (!f && !(f = fopen("gv_mmsnap.bin", "wb")))
        return;
    memset(&h, 0, sizeof(h));
    h.magic = 0x4E534D4Du;   /* "MMSN" */
    h.tick = n++;
    h.ms = GetTickCount64();
    h.lx = MEMF(src + SRC_LEFT_X_POS) - MEMF(src + SRC_LEFT_X_NEG);
    h.ly = MEMF(src + SRC_LEFT_Y_POS) - MEMF(src + SRC_LEFT_Y_NEG);
    h.rx = MEMF(src + SRC_RIGHT_X_POS) - MEMF(src + SRC_RIGHT_X_NEG);
    h.ry = MEMF(src + SRC_RIGHT_Y_POS) - MEMF(src + SRC_RIGHT_Y_NEG);
    h.body = MEM32(e + EN_BODY_YAW);
    h.cam = (uint32_t)g_cam.yaw;
    h.last_forward = g_last_forward;
    h.move_style = (uint32_t)g_gv_mods.move_style;
    h.player = player;
    h.entity = e;
    fwrite(&h, sizeof(h), 1, f);
    fwrite((void *)(uintptr_t)(e + g_xbox_mem_offset), 1, 0x800, f);
    fwrite((void *)(uintptr_t)(player + g_xbox_mem_offset), 1, 0x3000, f);
    if ((n % 120) == 0)
        fflush(f);
}

/* Strafe (kept 2026-12-14, r205): she faces the camera and moves toward the stick
 * without turning. The game turns two body-yaw fields together: its
 * movement follows +0x44 and she is drawn facing +0x54 (r204: steering +0x44
 * with +0x54 pinned to the camera slides her sideways facing the reticle;
 * the other way round she only ever went forward). The back half
 * backpedals with +0x44 mirrored into the front half, so a backward boost is
 * the game's own back boost; with a forward push toward the camera it
 * played a forward boost facing the camera (r204). Letting go leaves +0x44
 * where it is until she has stopped: turning it back at once sent her
 * coasting forward (r204). Returns the (signed) push for the game. */
#define STRAFE_BACK_ENTER (110.0f * 3.14159265f / 180.0f)
#define STRAFE_BACK_EXIT  (70.0f * 3.14159265f / 180.0f)
static int g_strafe_back;

static float strafe_tick(uint32_t e, float stick, float mag, int active, int moving,
                         int32_t *heading_out)
{
    int32_t heading, diff, max_step, step;
    float c, forward = 0.0f;
    if (active) {
        float a = fabsf(stick), m = stick;
        if (g_strafe_back ? a < STRAFE_BACK_EXIT : a > STRAFE_BACK_ENTER)
            g_strafe_back = !g_strafe_back;
        if (g_strafe_back)
            m = stick > 0.0f ? stick - 3.14159265f : stick + 3.14159265f;
        heading = g_cam.yaw + (int32_t)(m * (32768.0f / 3.14159265f));
    } else {
        heading = moving ? (int32_t)MEM32(e + EN_BODY_YAW) : g_cam.yaw;
        if (!moving)
            g_strafe_back = 0;
    }
    diff = angle_diff(heading, (int32_t)MEM32(e + EN_BODY_YAW));
    max_step = (int32_t)(g_gv_mods.turn_speed * ANGLE_UNITS_PER_DEG * TICK_SECONDS);
    step = diff > max_step ? max_step : diff < -max_step ? -max_step : diff;
    MEM32(e + EN_BODY_YAW) = MEM32(e + EN_BODY_YAW) + (uint32_t)step;
    MEM32(e + EN_BODY_YAW_B) = MEM32(e + EN_BODY_YAW_B) +
        (uint32_t)(int32_t)angle_diff(g_cam.yaw, (int32_t)MEM32(e + EN_BODY_YAW_B));
    *heading_out = heading;
    if (!active)
        return 0.0f;
    c = cosf((float)(diff - step) * (3.14159265f / 32768.0f));
    if (mag > 1.0f) mag = 1.0f;
    forward = c > 0.0f ? mag * c : 0.0f;
    if (moving && forward < mag * TURN_PUSH_MIN)
        forward = mag * TURN_PUSH_MIN;
    return g_strafe_back ? -forward : forward;
}

static void input_enter(uint32_t player)
{
    uint32_t e = live_entity(player), src, mgr = MEM32(GV_INPUT_MANAGER);
    float lx, ly, rx, ry;

    gv_sensor_tick(player);
    g_saved.source = 0;
    if (!e || !guest_ptr(mgr))
        return;
    g_play_ms = GetTickCount64();
    if (g_dpad_log_ms && g_play_ms - g_dpad_log_ms < 200) {
        /* What the game made of a D-pad change in play: its action words. */
        fprintf(stderr, "[PADMOD] dpad in play: mgr held %08X pressed %08X, player %08X, "
                "entity state %u\n", MEM32(mgr + MGR_DIR_HELD), MEM32(mgr + MGR_DIR_PRESSED),
                MEM32(player + PL_DIR_HELD), MEM32(e + 0x154));
        g_dpad_log_ms = 0;
    }
    gv_watch_arm_read();
    if (g_mm_snap)
        mm_snapshot(player, e, mgr + GV_LIVE_SOURCE);
    g_last_forward = 0.0f;
    if (!free_look_on() && !g_gv_mods.look_y_normal && !g_gv_mods.look_x_invert)
        return;
    src = mgr + GV_LIVE_SOURCE;
    g_saved.source = src;
    for (int i = 0; i < 8; i++)
        g_saved.words[i] = MEM32(src + k_stick_words[i]);

    lx = axis(src, SRC_LEFT_X_POS, SRC_LEFT_X_NEG);
    ly = axis(src, SRC_LEFT_Y_POS, SRC_LEFT_Y_NEG);
    rx = axis(src, SRC_RIGHT_X_POS, SRC_RIGHT_X_NEG);
    ry = axis(src, SRC_RIGHT_Y_POS, SRC_RIGHT_Y_NEG);
    if (g_gv_mods.look_x_invert)
        rx = -rx;
    if (g_gv_mods.look_y_normal)
        ry = -ry;

    if (!free_look_on()) {
        /* Original offset look, only flipped. */
        set_axis(src, SRC_RIGHT_X_POS, SRC_RIGHT_X_NEG, rx);
        set_axis(src, SRC_RIGHT_Y_POS, SRC_RIGHT_Y_NEG, ry);
        return;
    }

    if (g_cam.entity != e) {
        g_cam.entity = e;
        g_cam.yaw = (int32_t)(MEM32(e + EN_LOOK_YAW) & 0xFFFFu);
        g_cam.pitch = (int32_t)MEM32(e + EN_LOOK_PITCH);
    }
    /* The game's right Y of -1 pitches to +14063: keep that sense. */
    g_cam.pitch -= (int32_t)(ry * g_gv_mods.look_pitch_speed * ANGLE_UNITS_PER_DEG * TICK_SECONDS);
    if (g_cam.pitch < PITCH_MIN) g_cam.pitch = PITCH_MIN;
    if (g_cam.pitch > PITCH_MAX) g_cam.pitch = PITCH_MAX;
    set_axis(src, SRC_RIGHT_X_POS, SRC_RIGHT_X_NEG, 0.0f);
    set_axis(src, SRC_RIGHT_Y_POS, SRC_RIGHT_Y_NEG, 0.0f);

    {
        int32_t yaw_step = (int32_t)(rx * g_gv_mods.look_yaw_speed *
                                     ANGLE_UNITS_PER_DEG * TICK_SECONDS);
        if (g_gv_mods.move_style == GV_MOVE_ORIGINAL) {
            /* Free look alone: the right stick turns the body, and the
             * camera stays on it. Left X still turns it as before. */
            turn_body(e, yaw_step);
            g_cam.yaw = (int32_t)(MEM32(e + EN_BODY_YAW) & 0xFFFFu);
            return;
        }
        g_cam.yaw = (g_cam.yaw + yaw_step) & 0xFFFF;
    }
    /* A bumper flip is playing: the game gets the stick and its direction
     * bits as the pad gave them (side or back, plus the click). */
    if (GetTickCount64() < g_flip_until_ms)
        return;

    {
        float mag = sqrtf(lx * lx + ly * ly);
        float forward = 0.0f;
        int32_t body_before = (int32_t)MEM32(e + EN_BODY_YAW);
        float stick = 0.0f;
        int32_t heading = 0;
        int back = 0, active = mag > STICK_DEAD_ZONE;
        /* What the game did with last tick's push: velocity along the body. */
        float along = mm_along(e);
        int running = along > RUN_ALONG_MIN;
        if (g_mm_recover && mm_speed(e) < STOPPED_SPEED)
            g_mm_recover = 0;
        if (g_gv_mods.move_style == GV_MOVE_STRAFE) {
            if (active)
                stick = atan2f(lx, -ly);
            forward = strafe_tick(e, stick, mag, active, mm_speed(e) > RUN_ALONG_MIN, &heading);
            back = forward < 0.0f;
        } else if (active) {
            /* Forward is -Y; positive yaw turns right. */
            stick = atan2f(lx, -ly);
            if (g_gv_mods.move_style == GV_MOVE_AIM_RUN) {
                /* Aim and Run: the legs turn toward the stick but stay within
                 * the game's own torso twist of the camera, so the torso
                 * stays on the reticle. The back half backpedals with the
                 * legs mirrored into the front half. */
                float legs = stick, twist = LEG_TWIST_MAX_DEG * (3.14159265f / 180.0f);
                back = fabsf(stick) > 0.5f * 3.14159265f;
                if (back)
                    legs = stick > 0.0f ? stick - 3.14159265f : stick + 3.14159265f;
                if (legs > twist) legs = twist;
                else if (legs < -twist) legs = -twist;
                heading = g_cam.yaw + (int32_t)(legs * (32768.0f / 3.14159265f));
            } else {
                /* Near straight back: face the camera's way and backpedal. */
                back = g_gv_mods.back_cone > 0.0f &&
                    3.14159265f - fabsf(stick) <=
                        g_gv_mods.back_cone * 0.5f * (3.14159265f / 180.0f);
                heading = g_cam.yaw +
                    (back ? 0 : (int32_t)(stick * (32768.0f / 3.14159265f)));
            }
            /* The game runs backwards although we push forward (a flip it
             * took as a backpedal, r196): let it stop, then start again. */
            if (!back && along < -RUN_ALONG_MIN)
                g_mm_recover = 1;
            int32_t body = (int32_t)MEM32(e + EN_BODY_YAW);
            int32_t diff = angle_diff(heading, body);
            /* A big turn goes the way past the camera's direction, so the
             * body never swings round behind the look on the way. */
            if (diff > FLIP_DIFF || diff < -FLIP_DIFF) {
                int32_t other = diff > 0 ? diff - 65536 : diff + 65536;
                int32_t mid = body + diff / 2, mid_other = body + other / 2;
                if (abs(angle_diff(mid_other, g_cam.yaw)) < abs(angle_diff(mid, g_cam.yaw)))
                    diff = other;
            }
            int32_t max_step = (int32_t)(g_gv_mods.turn_speed *
                                         ANGLE_UNITS_PER_DEG * TICK_SECONDS);
            int32_t step = diff > max_step ? max_step : diff < -max_step ? -max_step : diff;
            float left, c;
            turn_body(e, step);
            /* Run only as far as the body already faces the stick, but a
             * run already going keeps some push through the turn: once the
             * game stops it, it may not start again at this angle. */
            left = (float)(diff - step) * (3.14159265f / 32768.0f);
            c = cosf(left);
            if (mag > 1.0f) mag = 1.0f;
            forward = c > 0.0f ? mag * c : 0.0f;
            if (running && !back && forward < mag * TURN_PUSH_MIN)
                forward = mag * TURN_PUSH_MIN;
            if (g_mm_recover && !back)
                forward = 0.0f;
            if (back)
                forward = -forward;
        }
        set_axis(src, SRC_LEFT_X_POS, SRC_LEFT_X_NEG, 0.0f);
        set_axis(src, SRC_LEFT_Y_POS, SRC_LEFT_Y_NEG, -forward);
        g_last_forward = forward;
        {
            uint32_t dir = forward > DIR_PUSH_MIN ? DIR_UP : forward < -DIR_PUSH_MIN ? DIR_DOWN : 0;
            uint32_t prev = MEM32(player + PL_DIR_HELD) & DIR_BITS;
            MEM32(mgr + MGR_DIR_HELD) = (MEM32(mgr + MGR_DIR_HELD) & ~DIR_BITS) | dir;
            MEM32(mgr + MGR_DIR_PRESSED) = (MEM32(mgr + MGR_DIR_PRESSED) & ~DIR_BITS) | (dir & ~prev);
            MEM32(mgr + MGR_DIR_RELEASED) = (MEM32(mgr + MGR_DIR_RELEASED) & ~DIR_BITS) | (prev & ~dir);
        }
        if (g_mm_trace)
            mm_trace(player, e, lx, ly, active, stick, heading, body_before, back, forward);
    }
}

/* Never reached today: sub_00023760 leaves by tail jumps, so its exit hook
 * does not fire, and the live source keeps the rewritten sticks until the
 * pad layer writes the next frame's. Kept for a regenerated build where the
 * exit is traced. */
static void input_exit(void)
{
    if (!g_saved.source)
        return;
    for (int i = 0; i < 8; i++)
        MEM32(g_saved.source + k_stick_words[i]) = g_saved.words[i];
    g_saved.source = 0;
}

/* After sub_0001E4D0 has set the look from the (zeroed) right stick, point
 * it at the free-look camera instead. The copies keep their offsets. */
static void look_exit(uint32_t player)
{
    uint32_t e = live_entity(player);
    int32_t dy, dp;
    if (!e || !free_look_on() || g_cam.entity != e)
        return;
    /* Free look alone keeps the camera on the body, which left X may have
     * turned since the input hook. */
    if (g_gv_mods.move_style == GV_MOVE_ORIGINAL)
        g_cam.yaw = (int32_t)(MEM32(e + EN_BODY_YAW) & 0xFFFFu);
    dy = angle_diff(g_cam.yaw, (int32_t)MEM32(e + EN_LOOK_YAW));
    dp = g_cam.pitch - (int32_t)MEM32(e + EN_LOOK_PITCH);
    MEM32(e + EN_LOOK_YAW) = MEM32(e + EN_LOOK_YAW) + (uint32_t)dy;
    MEM32(e + EN_LOOK_YAW_B) = MEM32(e + EN_LOOK_YAW_B) + (uint32_t)dy;
    MEM32(e + EN_LOOK_PITCH) = MEM32(e + EN_LOOK_PITCH) + (uint32_t)dp;
    MEM32(e + EN_LOOK_PITCH_B) = MEM32(e + EN_LOOK_PITCH_B) + (uint32_t)dp;
}

static void mods_init_once(void)
{
    static int initialized;
    if (!initialized) {
        initialized = 1;
        gv_mods_init();
    }
}

/* ── Pause menu ────────────────────────────────────────────────────────
 * sub_0003A410 runs the Start menu (this +0x214 state: 2 = choosing,
 * 3 = confirm box) and sub_00039CC0 draws it: text message 0x128
 * ("Continue / Retry / Return to Briefing / End Game", or 0x127 without
 * Continue when +0x230 is 1), cursor +0x204 moved by the input helper with
 * a maximum of 3, the highlight at y = 152 + 48 * cursor (+0x224) and
 * width (+0x228) from a four-entry table. A picks the cursor's item
 * (0 Continue, 1 Retry, 2 Briefing, 3 End Game), B jumps to Continue.
 *
 * Mods goes in as item 3 and End Game moves to 4: the messages point at
 * our text, the helper's maximum becomes 4, and around A the cursor is
 * renumbered to what the game's own switch expects. The text is drawn
 * centred, so two blank lines on top keep the items where the game's
 * fixed cursor positions are. */
#define PM_STATE        0x214u
#define PM_CURSOR       0x204u
#define PM_CURSOR_Y     0x224u
#define PM_CURSOR_W     0x228u
#define PM_NO_CONTINUE  0x230u
#define PM_CHOOSING     2
#define PM_ITEM_MODS    3
#define PM_ITEM_END     4
#define PM_NO_ITEM      5           /* the game's switch ignores it */
#define PM_CURSOR_CALL_RET 0x00039CF5u
#define MSG_PTR_NO_CONTINUE 0x00217FCCu   /* English message 0x127 */
#define MSG_PTR_CONTINUE    0x00217FD0u   /* English message 0x128 */
#define GV_GAME_SETTINGS    0x00233D90u   /* pointer; +0xA8 == 1: Japanese */
#define GV_PAD_EDGES        0x24u         /* on *GV_INPUT_MANAGER */
#define PAD_A               0x101u
#define CURSOR_W_EN         0x002010DCu   /* English widths; [4] is free */

/* \x80\x00 is the font's narrow space, used to centre each item. */
static const char k_menu_continue[] =
    " \r \r\x80\x00\x80\x00 Continue\r \r\x80\x00\x80\x00\x80\x00Retry\r \r"
    "Return to Briefing\r \r\x80\x00\x80\x00\x80\x00 Mods\r \r"
    "\x80\x00\x80\x00 End Game";
static const char k_menu_no_continue[] =
    " \r \r\x80\x00\x80\x00\x80\x00Retry\r \rReturn to Briefing\r \r"
    "\x80\x00\x80\x00\x80\x00 Mods\r \r\x80\x00\x80\x00 End Game";

uint32_t xbox_ContigAlloc(uint32_t size, uint32_t alignment);

#define PAGE_TEXT_MAX   512u
#define PAD_B           0x202u
#define PAGE_ROWS_MAX   5           /* the pause menu's five cursor slots */
/* Mods opens a root page of sub-pages; each page has up to five rows. B goes
 * up one page (from the root: back to the pause menu). */
enum { PG_ROOT, PG_CONTROLS, PG_DISPLAY, PG_ENH };
enum { ROOT_CONTROLS, ROOT_DISPLAY, ROOT_ENH, ROOT_BACK };
enum { ENH_RES, ENH_BACK };
enum { CTL_MOVE, CTL_FREE_LOOK, CTL_LOOK_Y, CTL_FLIPS, CTL_BACK };
/* Display is full at five rows: no Back row (B goes back, as on every page). */
enum { DSP_FRAME_RATE, DSP_ASPECT, DSP_FOV, DSP_HUD, DSP_HUD_SIZE };

static struct {
    uint32_t text;              /* guest copy of both strings */
    uint32_t orig_continue, orig_no_continue;
    float    orig_end_width;
    int      patched;
    uint32_t end_remapped;      /* menu whose End Game is item 3 for now */
    uint32_t page;              /* menu showing the Mods page, 0 = none */
    uint32_t page_text;         /* guest buffer for the Mods page */
    uint32_t page_no_continue;  /* the menu's +0x230, restored on leaving */
    float    main_widths[4];
    float    page_w4;           /* fifth row's highlight: rewritten by the menu */
    int      page_id;           /* PG_*: which page the Mods page shows */
    int      page_rows;
    int      title;             /* the pages are open on the title screen */
    int      title_row;         /* their cursor there */
} g_pm;

/* `menu` for the pages on the title screen, which have no pause menu: the
 * cursor is g_pm.title_row and nothing of the pause menu is touched. */
#define PAGE_TITLE 1u

static int english(void)
{
    uint32_t s = MEM32(GV_GAME_SETTINGS);
    return guest_ptr(s) && MEM32(s + 0xA8) != 1;
}

static void pm_patch(int on)
{
    if (on == g_pm.patched)
        return;
    if (on) {
        if (!g_pm.text) {
            uint32_t n1 = sizeof k_menu_continue, n2 = sizeof k_menu_no_continue;
            g_pm.text = xbox_ContigAlloc(n1 + n2 + PAGE_TEXT_MAX, 16);
            if (!g_pm.text)
                return;
            for (uint32_t i = 0; i < n1; i++)
                MEM8(g_pm.text + i) = (uint8_t)k_menu_continue[i];
            for (uint32_t i = 0; i < n2; i++)
                MEM8(g_pm.text + n1 + i) = (uint8_t)k_menu_no_continue[i];
            g_pm.page_text = g_pm.text + n1 + n2;
        }
        g_pm.orig_continue = MEM32(MSG_PTR_CONTINUE);
        g_pm.orig_no_continue = MEM32(MSG_PTR_NO_CONTINUE);
        g_pm.orig_end_width = MEMF(CURSOR_W_EN + 12);
        MEM32(MSG_PTR_CONTINUE) = g_pm.text;
        MEM32(MSG_PTR_NO_CONTINUE) = g_pm.text + sizeof k_menu_continue;
        MEMF(CURSOR_W_EN + 12) = 60.0f;          /* Mods, as wide as Retry */
    } else {
        MEM32(MSG_PTR_CONTINUE) = g_pm.orig_continue;
        MEM32(MSG_PTR_NO_CONTINUE) = g_pm.orig_no_continue;
        MEMF(CURSOR_W_EN + 12) = g_pm.orig_end_width;
    }
    g_pm.patched = on;
}

/* ── The Mods page ──────────────────────────────────────────────────
 * Shown in the pause menu's own box: message 0x128 is pointed at a text
 * we rebuild on every change, the cursor table widths are swapped for the
 * page's, and A/B are hidden from the game's handler, which would
 * otherwise act on Continue/Retry/... */
static void page_line(char *out, size_t *n, const char *s, int widest)
{
    /* Centre on the widest line: \x80\x00 is about 2.2 characters wide. */
    float lead = (float)(widest - (int)strlen(s)) * 0.5f;
    int codes = (int)(lead / 2.2f);
    int spaces = (int)(lead - codes * 2.2f + 0.5f);
    for (int i = 0; i < codes; i++) { out[(*n)++] = (char)0x80; out[(*n)++] = 0; }
    for (int i = 0; i < spaces; i++) out[(*n)++] = ' ';
    memcpy(out + *n, s, strlen(s));
    *n += strlen(s);
}

/* The current page's title and rows; returns the row count. */
static int page_rows(const char **title, char items[PAGE_ROWS_MAX][40])
{
    int n = 0;
    switch (g_pm.page_id) {
    case PG_CONTROLS:
        *title = "CONTROLS";
        snprintf(items[n++], 40, "Movement: %s", k_move_style_names[g_gv_mods.move_style]);
        snprintf(items[n++], 40, "Free Camera: %s", free_look_on() ? "On" : "Off");
        snprintf(items[n++], 40, "Look Up/Down: %s", g_gv_mods.look_y_normal ? "Normal" : "Inverted");
        snprintf(items[n++], 40, "Bumper Flips: %s", g_gv_mods.bumper_flips ? "On" : "Off");
        snprintf(items[n++], 40, "Back");
        break;
    case PG_ENH: {
        int r = res_index(g_gv_mods.resolution);
        *title = "ENHANCEMENTS";
        snprintf(items[n++], 40, "Resolution: %s", k_res_names[r]);
        snprintf(items[n++], 40, "Back");
        break;
    }
    case PG_DISPLAY:
        *title = "DISPLAY";
        snprintf(items[n++], 40, "Frame Rate: %d", g_gv_mods.frame_rate_30 ? 30 : 60);
        snprintf(items[n++], 40, "Aspect: %s", g_gv_mods.wide ? "16:9" : "4:3");
        if (g_gv_mods.fov)
            snprintf(items[n++], 40, "Field of View: %d", g_gv_mods.fov);
        else
            snprintf(items[n++], 40, "Field of View: Game");
        snprintf(items[n++], 40, "HUD: %s", g_gv_mods.hud_hidden ? "Hidden" : "Shown");
        snprintf(items[n++], 40, "HUD Size: %d%%", hud_size_pct());
        break;
    default:
        *title = "MODS";
        snprintf(items[n++], 40, "Controls");
        snprintf(items[n++], 40, "Display");
        snprintf(items[n++], 40, "Enhancements");
        snprintf(items[n++], 40, "Back");
        break;
    }
    return n;
}

static void page_build(void)
{
    char items[PAGE_ROWS_MAX][40], out[PAGE_TEXT_MAX];
    const char *title;
    size_t n = 0;
    int widest = 4, rows = page_rows(&title, items);
    g_pm.page_rows = rows;
    if (g_pm.title || !g_pm.page_text)
        return;                               /* the title screen draws its own */
    for (int i = 0; i < rows; i++) {
        int l = (int)strlen(items[i]);
        float w = 10.0f * (float)l + 10.0f;   /* about 10 units a character, as the game's own */
        if (l > widest) widest = l;
        if (i < 4)
            MEMF(CURSOR_W_EN + 4 * i) = w;
        else
            g_pm.page_w4 = w;                 /* set before each cursor call */
    }
    if ((int)strlen(title) > widest)
        widest = (int)strlen(title);
    /* Six text slots, as the main menu's blank line and five items, keep the
     * rows on the game's fixed cursor positions: the title, the rows, and a
     * blank slot for each row short of five. */
    page_line(out, &n, title, widest);
    for (int i = 0; i < rows; i++) {
        memcpy(out + n, "\r \r", 3); n += 3;
        page_line(out, &n, items[i], widest);
    }
    for (int i = rows; i < PAGE_ROWS_MAX; i++) {
        memcpy(out + n, "\r \r ", 4); n += 4;
    }
    out[n++] = 0;
    for (size_t i = 0; i < n && i < PAGE_TEXT_MAX; i++)
        MEM8(g_pm.page_text + i) = (uint8_t)out[i];
}

/* Show page `id` with the cursor on `row`. */
static void page_show(uint32_t menu, int id, int row)
{
    g_pm.page_id = id;
    page_build();
    if (menu == PAGE_TITLE)
        g_pm.title_row = row < g_pm.page_rows ? row : 0;
    else
        MEM32(menu + PM_CURSOR) = (uint32_t)(row < g_pm.page_rows ? row : 0);
}

static void page_open(uint32_t menu)
{
    for (int i = 0; i < 4; i++)
        g_pm.main_widths[i] = MEMF(CURSOR_W_EN + 4 * i);
    g_pm.page = menu;
    /* Without Continue the game skips item 0; the page has one. */
    g_pm.page_no_continue = MEM32(menu + PM_NO_CONTINUE);
    MEM32(menu + PM_NO_CONTINUE) = 0;
    page_show(menu, PG_ROOT, 0);
    MEM32(MSG_PTR_CONTINUE) = g_pm.page_text;
}

static void page_close(uint32_t menu, int to_mods_item)
{
    if (menu == PAGE_TITLE) {
        g_pm.title = 0;
        return;
    }
    for (int i = 0; i < 4; i++)
        MEMF(CURSOR_W_EN + 4 * i) = g_pm.main_widths[i];
    MEM32(MSG_PTR_CONTINUE) = g_pm.text;
    if (menu == g_pm.page) {
        MEM32(menu + PM_NO_CONTINUE) = g_pm.page_no_continue;
        if (to_mods_item)
            MEM32(menu + PM_CURSOR) = PM_ITEM_MODS;
    }
    g_pm.page = 0;
}

void nv2a_set_frame_divider(int n);   /* toolkit, frame-divider.patch */

static void apply_resolution(void)
{
    int lines = k_res_lines[res_index(g_gv_mods.resolution)];
    if (lines != g_res_active) {
        g_res_active = lines;
        d3d8_RequestRenderScale((float)lines / 480.0f);
    }
}

static void apply_display(void)
{
    nv2a_set_frame_divider(g_gv_mods.frame_rate_30 ? 2 : 1);
}

/* Left/right on a slider row: dir -1 or +1. Returns 1 if it was one. */
static int page_slide(int row, int dir)
{
    if (g_pm.page_id == PG_DISPLAY && row == DSP_FOV) {
        /* From Game, one step either side of the game's own view (to 5). */
        int g = game_fov_deg() ? game_fov_deg() : FOV_GAME;
        int v = g_gv_mods.fov ? g_gv_mods.fov + dir * FOV_STEP
                              : (g + FOV_STEP / 2) / FOV_STEP * FOV_STEP + dir * FOV_STEP;
        g_gv_mods.fov = v < FOV_MIN ? FOV_MIN : v > FOV_MAX ? FOV_MAX : v;
    } else if (g_pm.page_id == PG_ENH && row == ENH_RES) {
        int i = res_index(g_gv_mods.resolution) + dir;
        g_gv_mods.resolution = k_res_lines[i < 0 ? 0 : i >= RES_COUNT ? RES_COUNT - 1 : i];
        apply_resolution();
    } else if (g_pm.page_id == PG_DISPLAY && row == DSP_HUD_SIZE) {
        int v = hud_size_pct() + dir * HUD_SIZE_STEP;
        g_gv_mods.hud_size = v < HUD_SIZE_MIN ? HUD_SIZE_MIN : v > 100 ? 100 : v;
    } else {
        return 0;
    }
    mods_save();
    fprintf(stderr, "[MODS] page: fov=%d hud_size=%d resolution=%d (now %d)\n", g_gv_mods.fov,
            hud_size_pct(), k_res_lines[res_index(g_gv_mods.resolution)], g_res_active);
    page_build();
    return 1;
}

/* B, or a Back row: up one page; from the root, back to the pause menu. */
static void page_back(uint32_t menu)
{
    if (g_pm.page_id == PG_ROOT)
        page_close(menu, 1);
    else
        page_show(menu, PG_ROOT, g_pm.page_id == PG_DISPLAY ? ROOT_DISPLAY
                                 : g_pm.page_id == PG_ENH ? ROOT_ENH : ROOT_CONTROLS);
}

static void page_pick(uint32_t menu, uint32_t item)
{
    switch (g_pm.page_id) {
    case PG_ROOT:
        if (item == ROOT_CONTROLS)
            page_show(menu, PG_CONTROLS, 0);
        else if (item == ROOT_DISPLAY)
            page_show(menu, PG_DISPLAY, 0);
        else if (item == ROOT_ENH)
            page_show(menu, PG_ENH, 0);
        else
            page_back(menu);
        return;
    case PG_CONTROLS:
        switch (item) {
        case CTL_MOVE:
            /* A picks the next style; Original comes round again after the last. */
            g_gv_mods.move_style = (g_gv_mods.move_style + 1) % GV_MOVE_STYLES;
            break;
        case CTL_FREE_LOOK:
            /* Every style but Original needs its own camera, so this turns both off. */
            if (free_look_on())
                g_gv_mods.move_style = GV_MOVE_ORIGINAL, g_gv_mods.free_look = 0;
            else
                g_gv_mods.free_look = 1;
            break;
        case CTL_LOOK_Y:
            g_gv_mods.look_y_normal = !g_gv_mods.look_y_normal;
            break;
        case CTL_FLIPS:
            g_gv_mods.bumper_flips = !g_gv_mods.bumper_flips;
            break;
        default:
            page_back(menu);
            return;
        }
        g_cam.entity = 0;   /* free look takes the camera again from the game's */
        break;
    case PG_DISPLAY:
        switch (item) {
        case DSP_FRAME_RATE:
            g_gv_mods.frame_rate_30 = !g_gv_mods.frame_rate_30;
            apply_display();
            break;
        case DSP_ASPECT:
            g_gv_mods.wide = !g_gv_mods.wide;
            gv_aspect_changed(g_gv_mods.wide);   /* the launcher's window takes the shape */
            break;
        case DSP_FOV:
            /* A steps up: Game, 60, 65 ... 100, Game. Left/right slide (page_slide). */
            g_gv_mods.fov = !g_gv_mods.fov ? FOV_MIN
                          : g_gv_mods.fov + FOV_STEP > FOV_MAX ? 0 : g_gv_mods.fov + FOV_STEP;
            break;
        case DSP_HUD:
            g_gv_mods.hud_hidden = !g_gv_mods.hud_hidden;
            break;
        case DSP_HUD_SIZE:
            /* A steps down: 100, 90 ... 50, 100. Left/right slide by 5. */
            g_gv_mods.hud_size = hud_size_pct() - 10 < HUD_SIZE_MIN ? 100 : hud_size_pct() - 10;
            break;
        default:
            page_back(menu);
            return;
        }
        break;
    case PG_ENH:
        switch (item) {
        case ENH_RES:
            /* A steps up and wraps; left/right slide (page_slide). */
            g_gv_mods.resolution = k_res_lines[(res_index(g_gv_mods.resolution) + 1) % RES_COUNT];
            apply_resolution();
            break;
        default:
            page_back(menu);
            return;
        }
        break;
    }
    mods_save();
    fprintf(stderr, "[MODS] page: move=%s freelook=%d look_y=%s bumper_flips=%d frame_rate=%d aspect=%s hud=%s\n",
            k_move_style_names[g_gv_mods.move_style], g_gv_mods.free_look,
            g_gv_mods.look_y_normal ? "normal" : "game", g_gv_mods.bumper_flips,
            g_gv_mods.frame_rate_30 ? 30 : 60, g_gv_mods.wide ? "16:9" : "4:3",
            g_gv_mods.hud_hidden ? "hide" : "show");
    fprintf(stderr, "[MODS] page: hud_size=%d resolution=%d (now %d)\n", hud_size_pct(),
            k_res_lines[res_index(g_gv_mods.resolution)], g_res_active);
    page_build();
}

/* ── The same pages on the title screen (gv_title.c draws them) ───────── */
void gv_mods_title_open(void)
{
    mods_init_once();
    g_pm.title = 1;
    page_show(PAGE_TITLE, PG_ROOT, 0);
}

int gv_mods_title_is_open(void) { return g_pm.title; }
void gv_mods_title_close(void) { g_pm.title = 0; }
int gv_mods_title_row(void) { return g_pm.title_row; }
int gv_mods_title_count(void) { return g_pm.page_rows; }
int gv_mods_title_page(void) { return g_pm.page_id; }

void gv_mods_title_set_row(int row)
{
    if (row >= 0 && row < g_pm.page_rows)
        g_pm.title_row = row;
}

/* The page's title and rows (up to five, 40 characters each). */
int gv_mods_title_rows(const char **title, char items[][40])
{
    return page_rows(title, items);
}

void gv_mods_title_a(void) { page_pick(PAGE_TITLE, (uint32_t)g_pm.title_row); }
void gv_mods_title_b(void) { page_back(PAGE_TITLE); }
void gv_mods_title_slide(int dir) { page_slide(g_pm.title_row, dir); }

void gv_menu_cursor(void)
{
    uint32_t menu = g_esi, ret = MEM32(g_esp), cur = MEM32(g_esp + 4);
    int ours = ret == PM_CURSOR_CALL_RET && g_pm.patched;
    if (ours && g_pm.page == menu) {
        MEM32(g_esp + 8) = (uint32_t)(g_pm.page_rows - 1);
        if (g_pm.page_rows > 4)
            MEMF(CURSOR_W_EN + 16) = g_pm.page_w4;
        sub_00015680();
        return;
    }
    if (ours) {
        MEM32(g_esp + 8) = PM_ITEM_END;          /* the maximum */
        /* Item 4's width is read from just past the table, a word the menu
         * rewrites after reading it. */
        MEMF(CURSOR_W_EN + 16) = g_pm.orig_end_width;
    }
    sub_00015680();
    /* Without Continue, the game turns a wrap to item 0 into item 3 when
     * coming up from item 1: that is End Game, now item 4. */
    if (ours && MEM32(menu + PM_NO_CONTINUE) == 1 && g_eax == 0 && cur == 1)
        g_eax = PM_ITEM_END;
}

void gv_pause_menu(void)
{
    uint32_t menu = g_ecx, mgr = MEM32(GV_INPUT_MANAGER);
    uint32_t state, cur, y, w;
    int picked_mods = 0;

    mods_init_once();
    g_pause_ms = GetTickCount64();
    pm_patch(g_gv_mods.pause_menu && english());
    if (!g_pm.patched) {
        sub_0003A410();
        return;
    }
    state = MEM32(menu + PM_STATE);
    cur = MEM32(menu + PM_CURSOR);
    if (g_pm.page && (g_pm.page != menu || state != PM_CHOOSING))
        page_close(g_pm.page, 0);   /* closed some other way (Start) */
    if (g_pm.page == menu) {
        uint32_t edges = guest_ptr(mgr) ? MEM32(mgr + GV_PAD_EDGES) : 0;
        if (edges)
            MEM32(mgr + GV_PAD_EDGES) = edges & ~(PAD_A | PAD_B);
        sub_0003A410();
        if (edges)
            MEM32(mgr + GV_PAD_EDGES) = edges;
        if (MEM32(menu + PM_STATE) != PM_CHOOSING)
            page_close(menu, 0);
        else if (edges & PAD_A)
            page_pick(menu, MEM32(menu + PM_CURSOR));
        else if (edges & PAD_B)
            page_back(menu);
        else if (guest_ptr(mgr)) {
            /* Slider rows: D-pad (0x04/0x08) or stick (0x100/0x200) left/right. */
            uint32_t pressed = MEM32(mgr + MGR_DIR_PRESSED);
            int row = (int)MEM32(menu + PM_CURSOR);
            if (pressed & 0x104u)
                page_slide(row, -1);
            else if (pressed & 0x208u)
                page_slide(row, +1);
        }
        return;
    }
    if (g_pm.end_remapped == menu && state == PM_CHOOSING) {
        /* Back from End Game's confirm box. */
        MEM32(menu + PM_CURSOR) = cur = PM_ITEM_END;
        g_pm.end_remapped = 0;
    }
    y = MEM32(menu + PM_CURSOR_Y);
    w = MEM32(menu + PM_CURSOR_W);
    if (state == PM_CHOOSING && guest_ptr(mgr) &&
            (MEM32(mgr + GV_PAD_EDGES) & PAD_A) != 0) {
        if (cur == PM_ITEM_MODS) {
            MEM32(menu + PM_CURSOR) = PM_NO_ITEM;
            picked_mods = 1;
        } else if (cur == PM_ITEM_END) {
            MEM32(menu + PM_CURSOR) = PM_ITEM_MODS;
            g_pm.end_remapped = menu;
        }
    }
    sub_0003A410();
    if (picked_mods || g_pm.end_remapped == menu) {
        /* The draw ran with the renumbered cursor: keep the highlight. */
        MEM32(menu + PM_CURSOR_Y) = y;
        MEM32(menu + PM_CURSOR_W) = w;
    }
    if (picked_mods) {
        MEM32(menu + PM_CURSOR) = PM_ITEM_MODS;
        if (MEM32(menu + PM_STATE) == PM_CHOOSING)
            page_open(menu);
    }
    if (g_pm.end_remapped == menu && MEM32(menu + PM_STATE) == PM_CHOOSING) {
        MEM32(menu + PM_CURSOR) = PM_ITEM_END;   /* A did not take */
        g_pm.end_remapped = 0;
    }
}

void gv_mods_trace(uint32_t va, int is_exit)
{
    mods_init_once();
    if (va == GV_FN_PLAYER_INPUT) {
        if (!is_exit)
            input_enter(g_ecx);
        else
            input_exit();
    } else if (va == GV_FN_PLAYER_LOOK) {
        if (!is_exit) {
            g_look_player = g_ecx;
        } else
            look_exit(g_look_player);
    }
}

/* ── Widescreen: the main camera ──────────────────────────────────────
 * sub_00154740 builds the camera projection at 0x22ACD0 and copies it to
 * the engine's own copy (0x271298) before D3D's SetTransform. It never
 * computes m00 (0x22ACD0): that stays the constant 1.0 = cot(45 deg), so
 * Gun Valkyrie holds the horizontal view at 90 degrees and derives
 * m11 = (640/480) / tan(45 deg) = 1.3333 from its viewport ints at
 * 0x271278/0x27127C (r212). Widening the viewport would keep 90 degrees
 * across and lose height (Vert-). For 16:9 Hor+ the mod keeps m11 (73.7
 * degrees up/down) and sets m00 to 0.75 x the game's own value (106.3
 * degrees across), once a frame from the pad hook; sub_00154740 picks it up
 * on every projection it builds, the engine's copy included. A value the
 * game writes itself becomes the new base. */
#define CAM_PROJ_M00    0x0022ACD0u
#define WIDE_M00_SCALE  0.75f       /* (4/3) / (16/9) */

/* Field of view and widescreen.
 * The camera (ecx of sub_00154740) holds its horizontal view as an angle at
 * +0x48 (int, 1/65536 turn: 16384 = 90 degrees in the attract demo, about
 * 75 in play), and the game recomputes from it the projection's w-scale
 * +0x54 = tan(half) and a focal length +0x50 = (W/2) / tan(half). The
 * projection builder sub_00154740 adds the aspect: m00 (0x22ACD0) is a
 * constant 1.0 and m11 = W / (H * +0x60), +0x60 = 1.0. Some things (enemies,
 * the sky, some objects) are drawn through the focal length with square
 * pixels, so the camera's own fields must stay the game's: changing the
 * angle for 16:9 made them drift against the terrain (operator, r220).
 * So the picture is widened in the builder only: k = tan(game's half view)
 * / tan(F/2); m00 = base x k (x 0.75 for 16:9) and, for the builder call
 * only, +0x60 / k. The view cone the game culls with (sub_00154310) is
 * widened to match the picture for its call only (gv_cone_pre below); left
 * at the game's, it culled what the wider picture shows: pop-in at the
 * edges (operator, r216). Both builders are defined outright in
 * recomp_manual.c. The slider is in real horizontal degrees at 4:3 (FOV
 * 100 at 16:9 is about 116 across). Operator OK r225, 2026-12-15. */
#define CAM_FOV_ANGLE   0x48u
#define CAM_TAN_HALF    0x60u
#define ANG_UNITS_PER_RAD (65536.0f / 6.28318531f)
static float g_m00_base, g_m00_written = -1.0f;
static int g_game_fov;              /* the game's own view, degrees (for the page) */

static int game_fov_deg(void)
{
    return g_game_fov;
}

/* tan(half the game's own horizontal view), from the camera's angle. */
static float cam_tan_half(uint32_t cam)
{
    int32_t ang = (int32_t)MEM32(cam + CAM_FOV_ANGLE);
    if (ang <= 0 || ang >= 32768)
        return 0.0f;
    g_game_fov = (int)((float)ang * (360.0f / 65536.0f) + 0.5f);
    return tanf((float)ang * 0.5f / ANG_UNITS_PER_RAD);
}

/* k: how much narrower the chosen view's tangent is than the game's (1 = game). */
static float fov_k(float tan_game)
{
    uint64_t now = GetTickCount64();
    if (!g_gv_mods.fov || !(tan_game > 0.0f))
        return 1.0f;
    /* Only in play (the player's input tick, or the pause menu, within the
     * last half second). Cutscene cameras keep the game's own lens: the
     * opening's room shot is framed tight on purpose, and forcing the slider's
     * view there showed what the original crops out (operator, 2026-12-17,
     * checked against the original). */
    if (!((g_play_ms && now - g_play_ms < 500) || (g_pause_ms && now - g_pause_ms < 500)))
        return 1.0f;
    return tan_game / tanf((float)g_gv_mods.fov * (0.5f * 3.14159265f / 180.0f));
}

static void cam_log(uint32_t cam, const char *where)
{
    static float last[12];
    static int lines;
    float v[12];
    int changed = 0;
    if (!getenv("GV_CAM_LOG") || !guest_ptr(cam))
        return;
    for (int i = 0; i < 12; i++) {
        v[i] = MEMF(cam + 0x40 + 4 * i);
        if (v[i] != last[i]) changed = 1;
    }
    if (changed && lines++ < 30) {
        memcpy(last, v, sizeof(last));
        fprintf(stderr, "[CAM] %s %08X +48 %d(int) +50 %g +54 %g +60 %g | cone %g %g %g %g %g %g %g %g | m00 %g\n",
                where, cam, (int)MEM32(cam + 0x48), v[4], v[5], v[8],
                MEMF(0x271218), MEMF(0x27121C), MEMF(0x271220), MEMF(0x271224),
                MEMF(0x271228), MEMF(0x27122C), MEMF(0x271230), MEMF(0x271234),
                MEMF(CAM_PROJ_M00));
    }
}

static float g_proj_c60;            /* +0x60 to put back after a builder call */
static uint32_t g_proj_cam;

void gv_projection_pre(uint32_t cam)
{
    float cur = MEMF(CAM_PROJ_M00), k, want;
    mods_init_once();
    {
        /* GV_RES_SWITCH_AT=<builder calls>:<lines>: a live Resolution change
         * partway through a run (test aid for the attract demo). */
        static int calls, at = -1, lines;
        if (at == -1) {
            const char *e = getenv("GV_RES_SWITCH_AT");
            at = e && sscanf(e, "%d:%d", &at, &lines) == 2 ? at : 0;
        }
        if (at > 0 && ++calls == at) {
            fprintf(stderr, "[MODS] test: resolution -> %d lines at projection call %d\n", lines, calls);
            g_gv_mods.resolution = lines;
            apply_resolution();
        }
    }
    cam_log(cam, "proj");
    if (cur != g_m00_written)
        g_m00_base = cur;           /* the game's own value */
    if (!(g_m00_base > 0.0f) || !guest_ptr(cam))
        return;
    k = fov_k(cam_tan_half(cam));
    {
        static float last_k = -1.0f;
        if (k != last_k && getenv("GV_CAM_LOG")) {
            fprintf(stderr, "[CAM] fov factor %.3f (game view %d deg, %s)\n", k, game_fov_deg(),
                    k == 1.0f ? "game's lens" : "slider");
            last_k = k;
        }
    }
    want = g_m00_base * k * (g_gv_mods.wide ? WIDE_M00_SCALE : 1.0f);
    MEMF(CAM_PROJ_M00) = want;
    g_m00_written = want;
    if (k != 1.0f) {
        g_proj_c60 = MEMF(cam + CAM_TAN_HALF);
        g_proj_cam = cam;
        MEMF(cam + CAM_TAN_HALF) = g_proj_c60 / k;
    }
}

void gv_projection_post(uint32_t cam)
{
    (void)cam;
    if (g_proj_cam) {
        MEMF(g_proj_cam + CAM_TAN_HALF) = g_proj_c60;
        g_proj_cam = 0;
    }
}

/* The cone (sub_00154310, view space, z forward): side planes x/z = +/- +0x54
 * with a radius margin 1/cos(+0x48 / 2); top/bottom y/z = +/- (H/2 x +0x60)
 * x +0x54 / (W/2) with margin 1/cos(atan2(H/2 x +0x60, +0x50)). The picture
 * (builder above) shows tan across = tanG / (k w) and up/down = 0.75 x +0x60
 * x tanG / k (tanG = the game's +0x54, w = 0.75 at 16:9 else 1). So for this
 * call: +0x48 and +0x54 = the picture's across, +0x60 x w, +0x50 x w x k,
 * which gives both slopes and both margins. Widening +0x48 alone (r222)
 * left the side slopes at the game's: pop-in at the sides (operator, r223). */
#define CAM_FOCAL       0x50u
#define CAM_W_SCALE     0x54u
static float g_cone_c50, g_cone_c54, g_cone_c60;
static uint32_t g_cone_ang, g_cone_cam;

void gv_cone_pre(uint32_t cam)
{
    float tan_game, k, w, tan_h;
    mods_init_once();
    if (!guest_ptr(cam) || (!g_gv_mods.fov && !g_gv_mods.wide))
        return;
    tan_game = cam_tan_half(cam);
    if (!(tan_game > 0.0f))
        return;
    k = fov_k(tan_game);
    w = g_gv_mods.wide ? WIDE_M00_SCALE : 1.0f;
    g_cone_cam = cam;
    g_cone_ang = MEM32(cam + CAM_FOV_ANGLE);
    g_cone_c50 = MEMF(cam + CAM_FOCAL);
    g_cone_c54 = MEMF(cam + CAM_W_SCALE);
    g_cone_c60 = MEMF(cam + CAM_TAN_HALF);
    tan_h = g_cone_c54 / (k * w);
    MEM32(cam + CAM_FOV_ANGLE) = (uint32_t)(int32_t)(2.0f * atanf(tan_h) * ANG_UNITS_PER_RAD + 0.5f);
    MEMF(cam + CAM_W_SCALE) = tan_h;
    MEMF(cam + CAM_TAN_HALF) = g_cone_c60 * w;
    MEMF(cam + CAM_FOCAL) = g_cone_c50 * w * k;
}

void gv_cone_post(uint32_t cam)
{
    (void)cam;
    if (g_cone_cam) {
        if (getenv("GV_CAM_LOG")) {
            static int lines;
            if (lines++ < 20)
                fprintf(stderr, "[CAM] cone-call +48 %d +50 %g +54 %g +60 %g | cone %g %g %g %g %g %g %g %g\n",
                        (int)MEM32(g_cone_cam + CAM_FOV_ANGLE), MEMF(g_cone_cam + CAM_FOCAL),
                        MEMF(g_cone_cam + CAM_W_SCALE), MEMF(g_cone_cam + CAM_TAN_HALF),
                        MEMF(0x271218), MEMF(0x27121C), MEMF(0x271220), MEMF(0x271224),
                        MEMF(0x271228), MEMF(0x27122C), MEMF(0x271230), MEMF(0x271234));
        }
        MEM32(g_cone_cam + CAM_FOV_ANGLE) = g_cone_ang;
        MEMF(g_cone_cam + CAM_FOCAL) = g_cone_c50;
        MEMF(g_cone_cam + CAM_W_SCALE) = g_cone_c54;
        MEMF(g_cone_cam + CAM_TAN_HALF) = g_cone_c60;
        cam_log(g_cone_cam, "cone");
        g_cone_cam = 0;
    }
}

void gv_mods_startup(void)
{
    const char *e = getenv("XBOXRECOMP_RENDER_SCALE");
    mods_init_once();
    if (e && *e) {
        /* Set from outside: it wins for this launch (clamped as the toolkit does). */
        double k = strtod(e, NULL);
        k = !(k >= 1.0) ? 1.0 : k > 6.0 ? 6.0 : k;
        g_res_active = (int)(480.0 * k + 0.5);
    } else {
        int lines = k_res_lines[res_index(g_gv_mods.resolution)];
        if (lines != 480) {
            char v[32];
            snprintf(v, sizeof(v), "%.4g", (double)lines / 480.0);
            _putenv_s("XBOXRECOMP_RENDER_SCALE", v);
        }
        g_res_active = lines;
    }
    fprintf(stderr, "[MODS] resolution: %d lines this launch (render scale %s)\n", g_res_active,
            getenv("XBOXRECOMP_RENDER_SCALE") ? getenv("XBOXRECOMP_RENDER_SCALE") : "1");
}

/* Hide HUD (Display > HUD, gv_mods.ini hud=, env GV_MOD_HUD=hide): read by
 * the HUD object's update (gv_hud_update, recomp_manual.c), which skips its
 * three draw calls while this is 1. */
int gv_hud_hidden(void)
{
    mods_init_once();
    return g_gv_mods.hud_hidden;
}

/* HUD Size (Display > HUD Size, gv_mods.ini hud_size=, env GV_MOD_HUD_SIZE).
 * The game draws 2D through a sprite renderer (global 0x233D5C, vtable
 * 0x1D6CC8) that queues 64-byte records; sub_000C3BA0 fills one: +0x00
 * texture/sprite, +0x08 layer, +0x10..+0x1C colours, and the four corners
 * in screen pixels at (+0x20,+0x24) (+0x28,+0x2C) (+0x30,+0x34) (+0x38,+0x3C).
 * The queue is drawn later in the frame. While the HUD object's update runs
 * (gv_hud_update, recomp_manual.c) each record filled is noted with the HUD
 * call that made it: the innermost guest return address inside the HUD
 * code (sub_0003E710 .. sub_0003EE30's end, 0x3E710-0x3F1D5) found on the
 * guest stack. Afterwards each such group (one HUD piece) is scaled about
 * the screen corner, edge middle or centre nearest it (by thirds of the
 * screen), so the pieces shrink and stay where they were. A group covering
 * most of the screen (a flash) is left alone.
 * Pieces whose place moves with a value use their component's anchor
 * instead (k_hud_fixed): the bottom-left gauge is the dial (ICALL at
 * 0x3E780) plus sub_0003B9B0 .. sub_0003C170 (call sites 0x3EAF7-0x3EB69),
 * laid out from the bottom-left corner (args (118,-92), (167,-53),
 * (70,-151)); its blue bar and red triangle move around the dial with the
 * boost, and by thirds they left the dial when high (operator, r229). */
#define HUD_SPR_MAX     2048
#define HUD_CODE_LO     0x0003E710u
#define HUD_CODE_HI     0x0003F1D6u
#define SCREEN_W_INT    0x00233D68u     /* ints the HUD uses for the screen size */
#define SCREEN_H_INT    0x00233D08u
static struct { uint32_t rec, key; } g_hud_spr[HUD_SPR_MAX];
/* Anchors in halves of the screen: 0 = left/top, 1 = middle, 2 = right/bottom. */
static const struct { uint32_t lo, hi; int ax, ay; } k_hud_fixed[] = {
    { 0x0003E780u, 0x0003EB6Au, 0, 2 },     /* bottom-left gauge */
};
static int g_hud_n, g_hud_active;

static int hud_size_pct(void)
{
    return g_gv_mods.hud_size >= HUD_SIZE_MIN && g_gv_mods.hud_size <= 100 ? g_gv_mods.hud_size : 100;
}

void gv_hud_scale_begin(void)
{
    mods_init_once();
    g_hud_n = 0;
    g_hud_active = hud_size_pct() < 100;
}

void gv_hud_sprite(uint32_t rec)
{
    uint32_t key = 0;
    if (!g_hud_active || g_hud_n >= HUD_SPR_MAX || !guest_ptr(rec))
        return;
    for (int i = 0; i < 256; i++) {
        uint32_t w = MEM32(g_esp + 4 * i);
        if (w >= HUD_CODE_LO && w < HUD_CODE_HI) {
            key = w;
            break;
        }
    }
    g_hud_spr[g_hud_n].rec = rec;
    g_hud_spr[g_hud_n].key = key;
    g_hud_n++;
}

void gv_hud_scale_end(void)
{
    float s, W, H;
    static int logged;
    if (!g_hud_active)
        return;
    g_hud_active = 0;
    s = (float)hud_size_pct() / 100.0f;
    W = (float)(int32_t)MEM32(SCREEN_W_INT);
    H = (float)(int32_t)MEM32(SCREEN_H_INT);
    if (!(W >= 320.0f && W <= 2048.0f))
        W = 640.0f;
    if (!(H >= 240.0f && H <= 2048.0f))
        H = 480.0f;
    for (int i = 0; i < g_hud_n; i++) {
        uint32_t key = g_hud_spr[i].key;
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, ax, ay, cx, cy;
        int first = 1;
        if (g_hud_spr[i].rec == 0)
            continue;                   /* done with an earlier group */
        for (int j = 0; j < i; j++)
            if (g_hud_spr[j].key == key) { first = 0; break; }
        if (!first)
            continue;
        for (int j = i; j < g_hud_n; j++) {
            if (g_hud_spr[j].key != key)
                continue;
            for (int c = 0; c < 4; c++) {
                float x = MEMF(g_hud_spr[j].rec + 0x20 + 8 * c);
                float y = MEMF(g_hud_spr[j].rec + 0x24 + 8 * c);
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
        cx = 0.5f * (x0 + x1);
        cy = 0.5f * (y0 + y1);
        ax = cx < W / 3.0f ? 0.0f : cx > 2.0f * W / 3.0f ? W : 0.5f * W;
        ay = cy < H / 3.0f ? 0.0f : cy > 2.0f * H / 3.0f ? H : 0.5f * H;
        for (size_t f = 0; f < sizeof(k_hud_fixed) / sizeof(k_hud_fixed[0]); f++) {
            if (key >= k_hud_fixed[f].lo && key < k_hud_fixed[f].hi) {
                ax = 0.5f * W * (float)k_hud_fixed[f].ax;
                ay = 0.5f * H * (float)k_hud_fixed[f].ay;
            }
        }
        if (logged < 64) {
            logged++;
            fprintf(stderr, "[HUD] piece %08X box %.0f,%.0f-%.0f,%.0f anchor %.0f,%.0f%s\n", key,
                    x0, y0, x1, y1, ax, ay,
                    (x1 - x0 > 0.75f * W || y1 - y0 > 0.75f * H) ? " (full screen: left alone)" : "");
        }
        if (x1 - x0 > 0.75f * W || y1 - y0 > 0.75f * H)
            continue;
        for (int j = i; j < g_hud_n; j++) {
            if (g_hud_spr[j].key != key)
                continue;
            for (int c = 0; c < 4; c++) {
                uint32_t r = g_hud_spr[j].rec + 0x20 + 8 * c;
                MEMF(r) = floorf(ax + (MEMF(r) - ax) * s + 0.5f);
                MEMF(r + 4) = floorf(ay + (MEMF(r + 4) - ay) * s + 0.5f);
            }
            if (j != i)
                g_hud_spr[j].rec = 0;
        }
    }
    g_hud_n = 0;
}

/* ── Bumper Flips (GV_MOD_BUMPER_FLIPS=1, Mods page) ──────────────────
 * Called by the XInputGetState override (recomp_manual.c) with the pad as
 * the game is about to see it; returns nonzero if it changed it. In play
 * only (a live player tick within 150 ms and no pause menu within 150 ms):
 *   - LB (the Xbox Black button) flips left and RB (White) flips right, the
 *     game's own flip: left stick to the side and a left-stick click. Both
 *     bumpers within 50 ms of each other flip back (stick down + click). One
 *     flip per press; the movement styles stand aside while it plays.
 *   - The timer (Black, LB) and map (White, RB) move to the D-pad: up sends
 *     Black (timer), down sends White (map); GV_MOD_DPAD_SWAP=1 swaps them.
 *     The bumpers stop sending Black/White, and D-pad up/down stop being
 *     up/down. The D-pad has no job in play (r206: it only sets the input
 *     manager's own bits, up 0x10/0x01000000, down 0x20/0x04000000, left
 *     0x04/0x00800000, right 0x08/0x02000000, never the movement bits
 *     0x40-0x200, and the operator saw nothing happen).
 * Any D-pad change in play is reported with what the game made of it (the
 * next player tick logs the action words), on or off. Kept 2026-12-14
 * after r206 (268 flips that session). */
#define XB_DPAD_UP      0x0001u
#define XB_DPAD_DOWN    0x0002u
#define XB_DPAD_ALL     0x000Fu
#define XB_LTHUMB       0x0040u
#define XB_BLACK        4
#define XB_WHITE        5
#define BUMPER_DOWN     64          /* analog value that counts as pressed */
#define FLIP_BOTH_MS    50          /* second bumper within this: a back flip */
#define FLIP_LEAD_MS    40          /* stick before the click */
#define FLIP_CLICK_MS   80          /* click held */
#define FLIP_TAIL_MS    40          /* stick after the click */

enum { FLIP_IDLE, FLIP_PENDING, FLIP_PLAYING, FLIP_WAIT_RELEASE };
enum { FLIP_LEFT, FLIP_RIGHT, FLIP_BACK };
static struct {
    int state, dir, first;
    uint64_t t0;
} g_flip;
static uint16_t g_last_dpad;

/* GV_PADFILE=<path> (tests): drive pad 0 from a text file, so a test can
 * walk the menus on its own. Each time the file's text changes, its words
 * are pressed in order: a b x y black white lt rt (analog buttons), start
 * back up down left right lthumb rthumb (digital), and "wait" (a 400 ms
 * pause). Each press is held 120 ms, then released for 180 ms. While words
 * remain, the real pad is ignored. */
static const char *const k_pad_words[] = {
    "a", "b", "x", "y", "black", "white", "lt", "rt",
    "up", "down", "left", "right", "start", "back", "lthumb", "rthumb", "wait",
    "tl", "tr", "tu", "td", "ml", "mr", "mf", "mb",
};
/* Test-only stick words (index 17+): tl/tr/tu/td push the right stick,
 * ml/mr/mf/mb the left stick, fully, for 400 ms. Applied by the pad read
 * through gv_padfile_sticks. */
static int16_t g_ps_stick[4];   /* lx, ly, rx, ry */
void gv_padfile_sticks(int16_t *lx, int16_t *ly, int16_t *rx, int16_t *ry)
{
    if (g_ps_stick[0] || g_ps_stick[1]) { *lx = g_ps_stick[0]; *ly = g_ps_stick[1]; }
    if (g_ps_stick[2] || g_ps_stick[3]) { *rx = g_ps_stick[2]; *ry = g_ps_stick[3]; }
}
static const uint16_t k_pad_digital[] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 };

static void pad_script(uint16_t *buttons, uint8_t *analog)
{
    static int on = -1;
    static char path[260], text[512];
    static int queue[128], nq, iq;
    static uint64_t next_poll, step_end;
    static int phase;   /* 0 idle, 1 pressed, 2 released */
    uint64_t now = GetTickCount64();
    if (on < 0) {
        const char *e = getenv("GV_PADFILE");
        on = e && *e;
        if (on)
            snprintf(path, sizeof(path), "%s", e);
    }
    if (!on)
        return;
    if (now >= next_poll && iq >= nq) {
        char buf[512];
        size_t n = 0;
        FILE *f = fopen(path, "r");
        next_poll = now + 100;
        if (f) {
            n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
        }
        buf[n] = 0;
        if (strcmp(buf, text) != 0) {
            char tmp[512], *tok;
            strcpy(text, buf);
            strcpy(tmp, buf);
            nq = iq = 0;
            for (tok = strtok(tmp, " \t\r\n,"); tok && nq < 128; tok = strtok(NULL, " \t\r\n,"))
                for (int w = 0; w < (int)(sizeof(k_pad_words) / sizeof(k_pad_words[0])); w++)
                    if (!strcmp(tok, k_pad_words[w])) { queue[nq++] = w; break; }
            phase = 0;
            fprintf(stderr, "[PADFILE] %d presses: %s\n", nq, buf);
        }
    }
    if (iq >= nq) {
        memset(g_ps_stick, 0, sizeof(g_ps_stick));
        return;
    }
    *buttons = 0;
    memset(analog, 0, 8);
    if (phase == 0) {
        phase = 1;
        step_end = now + (queue[iq] >= 16 ? 400 : 120);
    }
    memset(g_ps_stick, 0, sizeof(g_ps_stick));
    if (phase == 1) {
        int w = queue[iq];
        if (w >= 17) {
            static const int8_t k[8][3] = { {2,-1,0},{2,1,0},{3,1,0},{3,-1,0},{0,-1,0},{0,1,0},{1,1,0},{1,-1,0} };
            g_ps_stick[k[w - 17][0]] = (int16_t)(k[w - 17][1] * 32767);
        } else if (w < 8)
            analog[w] = 0xFF;
        else if (w < 16)
            *buttons = k_pad_digital[w - 8];
        if (now >= step_end) {
            phase = 2;
            step_end = now + 180;
        }
    } else if (phase == 2 && now >= step_end) {
        phase = 0;
        iq++;
    }
}

int gv_mods_pad(uint16_t *buttons, uint8_t *analog, int16_t *lx, int16_t *ly)
{
    pad_script(buttons, analog);
    uint64_t now = GetTickCount64();
    int play = g_play_ms && now - g_play_ms < 150 && now - g_pause_ms > 150;
    int lb, rb, up, down;

    mods_init_once();
    gv_sensor_idle();
    if (play && (*buttons & XB_DPAD_ALL) != g_last_dpad) {
        fprintf(stderr, "[PADMOD] ms=%llu dpad %04X -> %04X in play (bumper flips %s)\n",
                (unsigned long long)now, g_last_dpad, *buttons & XB_DPAD_ALL,
                g_gv_mods.bumper_flips ? "on" : "off");
        g_dpad_log_ms = now;
    }
    g_last_dpad = *buttons & XB_DPAD_ALL;
    if (!g_gv_mods.bumper_flips || !play) {
        g_flip.state = FLIP_IDLE;
        g_flip_until_ms = 0;
        return 0;
    }
    lb = analog[XB_BLACK] >= BUMPER_DOWN;
    rb = analog[XB_WHITE] >= BUMPER_DOWN;
    up = (*buttons & XB_DPAD_UP) != 0;
    down = (*buttons & XB_DPAD_DOWN) != 0;
    if (g_gv_mods.dpad_swap) { int t = up; up = down; down = t; }
    analog[XB_BLACK] = up ? 255 : 0;
    analog[XB_WHITE] = down ? 255 : 0;
    *buttons &= (uint16_t)~(XB_DPAD_UP | XB_DPAD_DOWN);

    switch (g_flip.state) {
    case FLIP_IDLE:
        if (lb || rb) {
            g_flip.state = FLIP_PENDING;
            g_flip.first = lb ? FLIP_LEFT : FLIP_RIGHT;
            g_flip.t0 = now;
        }
        break;
    case FLIP_PENDING:
        if (lb && rb)
            g_flip.dir = FLIP_BACK;
        else if (now - g_flip.t0 >= FLIP_BOTH_MS || (!lb && !rb))
            g_flip.dir = g_flip.first;
        else
            break;
        g_flip.state = FLIP_PLAYING;
        g_flip.t0 = now;
        fprintf(stderr, "[PADMOD] ms=%llu bumper flip %s\n", (unsigned long long)now,
                g_flip.dir == FLIP_BACK ? "back" : g_flip.dir == FLIP_LEFT ? "left" : "right");
        break;
    case FLIP_PLAYING:
        if (now - g_flip.t0 >= FLIP_LEAD_MS + FLIP_CLICK_MS + FLIP_TAIL_MS)
            g_flip.state = FLIP_WAIT_RELEASE;
        break;
    case FLIP_WAIT_RELEASE:
        if (!lb && !rb)
            g_flip.state = FLIP_IDLE;
        break;
    }
    if (g_flip.state == FLIP_PLAYING) {
        uint64_t t = now - g_flip.t0;
        *lx = g_flip.dir == FLIP_LEFT ? -32767 : g_flip.dir == FLIP_RIGHT ? 32767 : 0;
        *ly = g_flip.dir == FLIP_BACK ? -32767 : 0;
        if (t >= FLIP_LEAD_MS && t < FLIP_LEAD_MS + FLIP_CLICK_MS)
            *buttons |= XB_LTHUMB;
        else
            *buttons &= (uint16_t)~XB_LTHUMB;
        g_flip_until_ms = now + 50;
    }
    return 1;
}

/* ── Widescreen (Mods > Display > Aspect) ─────────────────────────────
 * sub_00154CA0 is the engine's SetTransform wrapper (reached only through
 * its device vtable, .rdata 0x1EFF8C, so recomp_lookup_manual can take
 * it): args (device, state, matrix), ret 12. For state 1, the projection,
 * it keeps its own copy at 0x271298 (used for anything the engine projects
 * to the screen) and passes the matrix to D3D's SetTransform (sub_0019AFE0).
 * For 16:9 a 4:3 perspective projection (m[2][3] = 1, m[3][3] = 0,
 * m00/m11 = 0.75) gets m00 scaled by 0.75: the same vertical view and a
 * third more to each side (Hor+), on a copy, so a matrix the engine keeps
 * and passes again is never scaled twice. The engine's copy is the scaled
 * one, so what it projects stays lined up with the picture. Every distinct
 * projection is logged once (state 1), for the FOV slider. */
#define PROJ_STATE      1
static uint32_t g_proj_scratch;

void gv_set_transform(void)
{
    uint32_t state = MEM32(g_esp + 8), m = MEM32(g_esp + 12);
    mods_init_once();
    if (state == PROJ_STATE && guest_ptr(m)) {
        float m00 = MEMF(m + 0x00), m11 = MEMF(m + 0x14);
        float m23 = MEMF(m + 0x2C), m33 = MEMF(m + 0x3C);
        int persp = m23 > 0.0f && m33 > -0.001f && m33 < 0.001f && m11 > 0.0f;
        float ratio = persp ? m00 / m11 : 0.0f;
        {
            static float seen[16][2];
            static int nseen;
            int k;
            for (k = 0; k < nseen; k++)
                if (fabsf(seen[k][0] - m00) < 1e-4f && fabsf(seen[k][1] - m11) < 1e-4f)
                    break;
            if (k == nseen && nseen < 16) {
                seen[nseen][0] = m00; seen[nseen][1] = m11; nseen++;
                fprintf(stderr, "[DISPLAY] projection %s m00=%.4f m11=%.4f ratio=%.4f "
                        "fovY=%.1f fovX=%.1f deg, near/far terms m22=%.4f m32=%.4f, caller ret %08X\n",
                        persp ? "perspective" : "other", m00, m11, ratio,
                        persp ? 2.0f * atanf(1.0f / m11) * 57.29578f : 0.0f,
                        persp && m00 > 0.0f ? 2.0f * atanf(1.0f / m00) * 57.29578f : 0.0f,
                        MEMF(m + 0x28), MEMF(m + 0x38), MEM32(g_esp));
            }
        }
        if (g_gv_mods.wide && persp && ratio > 0.74f && ratio < 0.76f) {
            if (!g_proj_scratch)
                g_proj_scratch = xbox_ContigAlloc(64, 16);
            if (g_proj_scratch) {
                for (int i = 0; i < 16; i++)
                    MEM32(g_proj_scratch + 4 * i) = MEM32(m + 4 * i);
                MEMF(g_proj_scratch) = m00 * 0.75f;
                MEM32(g_esp + 12) = g_proj_scratch;
            }
        }
    }
    sub_00154CA0();
}

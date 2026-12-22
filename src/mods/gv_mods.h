/* Gun Valkyrie gameplay mods: movement styles and camera.
 *
 * Every setting is read each frame, so a mods menu can change them while the
 * game runs. Until there is one they come from the environment (GV_MOD_*),
 * read once at startup by gv_mods_init(). */
#ifndef GV_MODS_H
#define GV_MODS_H

#include <stdint.h>

/* What the left stick does. Every style but Original moves relative to the
 * free camera; the Mods page cycles through them. Names are working names. */
enum {
    GV_MOVE_ORIGINAL = 0,   /* the game's own: left/right turn in place */
    GV_MOVE_TURN_RUN,       /* turns to the stick and runs (kept 2026-12-14, r202) */
    GV_MOVE_AIM_RUN,        /* legs within 40 deg of the reticle, torso on it (kept 2026-12-14, r203) */
    GV_MOVE_STRAFE,         /* faces the reticle, slides toward the stick (kept 2026-12-14, r205) */
    GV_MOVE_STYLES
};

typedef struct GvModSettings {
    int   move_style;   /* GV_MOVE_* */
    /* Right stick turns the camera at a rate and the view stays where it is
     * left, instead of offsetting from the body and snapping back. On
     * whenever move_style is not Original, since the camera is then its own. */
    int   free_look;
    /* Push up to look up (the game's own vertical look is inverted). */
    int   look_y_normal;
    /* Push left to look right. */
    int   look_x_invert;
    float look_yaw_speed;     /* degrees per second at full stick */
    float look_pitch_speed;   /* degrees per second at full stick */
    float turn_speed;         /* Turn and Run body turn, degrees per second */
    /* Turn and Run: a stick within this many degrees of straight back (half
     * each side) keeps the body facing the camera and backpedals, as the
     * original controls do. 0 = always turn and run. */
    float back_cone;
    /* Adds "Mods" to the pause menu, before End Game. */
    int   pause_menu;
    /* In play, LB/RB flip left/right and both flip back; map and timer move
     * from the bumpers to D-pad up/down (dpad_swap swaps those two). */
    int   bumper_flips;
    int   dpad_swap;
    /* Display: show every other frame (30 fps), game speed unchanged. */
    int   frame_rate_30;
    /* Display: 16:9 (a wider view, Hor+) instead of 4:3. */
    int   wide;
    /* Display: horizontal field of view in degrees at 4:3, 60-100 (0 = the
     * game's own, about 75 in play); 16:9 widens from there. */
    int   fov;
    /* Display: hide the HUD (gauges, radar, counters; gv_hud_hidden). */
    int   hud_hidden;
    /* Display: HUD size in percent, 50-100 (0 = 100, the game's). */
    int   hud_size;
    /* Enhancements: render lines, 480 (the game's) up to 2160 (4K); takes
     * effect at the next launch (gv_mods_startup). */
    int   resolution;
} GvModSettings;

extern GvModSettings g_gv_mods;

void gv_mods_init(void);
/* From recomp_trace_enter/exit for the hooked functions (trace-functions). */
void gv_mods_trace(uint32_t va, int is_exit);
/* recomp_lookup_manual overrides: the pause menu (sub_0003A410, a vtable
 * method) and the menu cursor helper (sub_00015680, input vtable +0x74). */
void gv_pause_menu(void);
void gv_menu_cursor(void);
/* The XInputGetState override's pad, before the game sees it (Bumper Flips).
 * Returns nonzero if it changed it. analog: the eight analog buttons. */
int gv_mods_pad(uint16_t *buttons, uint8_t *analog, int16_t *lx, int16_t *ly);
void gv_padfile_sticks(int16_t *lx, int16_t *ly, int16_t *rx, int16_t *ry);
/* recomp_lookup_manual override of the engine's SetTransform wrapper
 * sub_00154CA0 (widescreen). */
void gv_set_transform(void);
/* Around the camera projection builder sub_00154740 (recomp_manual.c). */
void gv_projection_pre(uint32_t camera);
void gv_projection_post(uint32_t camera);
/* Hide HUD: 1 while the HUD's draws are to be skipped (recomp_manual.c,
 * gv_hud_update). */
int gv_hud_hidden(void);
/* From main() before the window and D3D device exist: loads the saved
 * choices and sets XBOXRECOMP_RENDER_SCALE from the Resolution choice
 * unless the environment already sets it. */
void gv_mods_startup(void);
/* HUD size: around the HUD object's update (gv_hud_update), and from the
 * sprite-record filler sub_000C3BA0 for each record it fills. */
void gv_hud_scale_begin(void);
void gv_hud_sprite(uint32_t record);
void gv_hud_scale_end(void);
/* Around the view-cone builder sub_00154310 (recomp_manual.c). */
void gv_cone_pre(uint32_t camera);
void gv_cone_post(uint32_t camera);

#endif

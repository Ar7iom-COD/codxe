#include "pch.h"
#include "events.h"
#include "cj_tas.h"
#include "cg.h"

namespace iw3
{
namespace mp
{

// ============================================================
// v125 BOOT-FREEZE (diagnostic + candidate fix)
//
// EVIDENCE SO FAR
//   v123: cg::cg() reaches checkpoint 12 then hangs. Both fork-only detours
//         (R_DrawStretchPic 0x8216BAE8, ClientSideEffectsRegister 0x82328470)
//         install fine -- RETIRED as suspects.
//   v124: the hang is the call to Dvar_RegisterString("ct_camo", ...) -- dvar
//         #72 of 119 and the FIRST Dvar_RegisterString in the ctor. The 71
//         Bool/Int registrations before it all return.
//   Binary: Dvar_RegisterString (0x821D1040) -> Dvar_RegisterNew (0x821D4958)
//         -> type-7 branch -> Dvar_CopyString (0x821D6F40) -> SL_GetString
//         (0x8221F268). SL_GetString opens with RtlEnterCriticalSection() and
//         then walks hash chains in unbounded do/while loops. Bool and Int
//         dvars never enter that path. Xenia logs "Added handle:... XObject"
//         at the exact moment of the hang, which is what an
//         RtlEnterCriticalSection wait allocates.
//   Dvar pool is NOT the issue: the overflow guard in Dvar_RegisterNew trips at
//         0xFFF (4096) dvars; we are at 72.
//
//   v125: deferring the 10 string dvars out of the ctor moved the hang forward
//         two modules -- straight onto clipmap::clipmap(), whose ONLY notable
//         statement is Dvar_RegisterString("noclip_brushes", ...). Root cause
//         confirmed and general: ANY Dvar_RegisterString at DLL_PROCESS_ATTACH
//         hangs on the current Xenia.
//
// WHY STOCK CODXE DOES NOT HANG
//   Upstream codxe commit 77bd823 ("refactor: better init system", #161) moved
//   every Dvar_Register* out of the module constructors into an
//   Events::OnDvarInit callback, which fires from a detour on Com_InitDvars
//   (0x82236990). This fork is based on 512a7b9 -- the commit immediately BEFORE
//   that refactor -- so it still registers dvars at attach.
//
// THE FIX (v126)
//   String dvars are registered from Events::OnDvarInit, i.e. right after the
//   engine has built its dvar subsystem and the SL string table. Bool/Int dvars
//   stay in the ctor: they never touch SL, 109 of them registered cleanly in the
//   v125 log, and moving them would risk null pointers in code paths that read
//   them without a guard. Keep this change surgical.
//
// XN_DEFER_STRINGS 0 = original behaviour (register strings in the ctor) -- this
//   WILL hang on Xenia; kept only so the change can be reverted in one line.
// XN_CGCTOR_TRACE   1 = keep the [cgctor]/[cgdvar] logging. Set to 0 once the
//   boot is confirmed good; nothing else depends on it.
// ============================================================
#define XN_CGCTOR_TRACE    1
#define XN_HOOK_STRETCHPIC 1
#define XN_HOOK_CSFX       1
#define XN_DEFER_STRINGS   1

#if XN_CGCTOR_TRACE
#define XN_CP(n, what) DbgPrint("[cgctor] %02d %s\n", (int)(n), what)
#define XN_DV(name)    DbgPrint("[cgdvar] %s\n", name)
#else
#define XN_CP(n, what) ((void)0)
#define XN_DV(name)    ((void)0)
#endif

dvar_s *bg_bobIdle = nullptr;

dvar_s *cg_scoreboardLabel_Score = nullptr;
dvar_s *cg_scoreboardLabel_Kills = nullptr;
dvar_s *cg_scoreboardLabel_Assists = nullptr;
dvar_s *cg_scoreboardLabel_Deaths = nullptr;

dvar_s *cg_draw_player_info = nullptr;
dvar_s *promod_terminal_exit = nullptr;

dvar_s *cg_no_muzzleflash = nullptr;
dvar_s *cg_no_gunsmoke = nullptr;
dvar_s *cg_fxkill = nullptr;   // FX despawn test: 0=auto-cycle, 1=impacts,2=flashes,3=tracer

dvar_s *cg_steady_ads = nullptr;
dvar_s *cg_steady_ads_sway = nullptr;
dvar_s *cg_drop_scope = nullptr;
dvar_s *cg_drop_scope_diag = nullptr;
dvar_s *cg_promod_weapons = nullptr;
dvar_s *cg_vm_hide = nullptr;
dvar_s *cg_promod_weapons_diag = nullptr;

// Crosshair (reticle) size writer: reticleCenterSize / reticleSideSize are two
// consecutive weaponDef ints in the _pad0 region just below damage (0x34C).
// ProMod never touches them; this resizes the hipfire crosshair cosmetically.
dvar_s *cg_reticle_size = nullptr;   // reticleSideSize for all weapons (0 = stock)
dvar_s *cg_reticle_center = nullptr; // reticleCenterSize (-1 = leave)
dvar_s *cg_reticle_off = nullptr;    // offset of reticleCenterSize (side = +4)
dvar_s *cg_reticle_diag = nullptr;

// v65 class-menu cap chamfer flip. GSC sets this true while the GSC class
// menu is open; the R_DrawStretchPic detour then V-flips every
// button_highlight_end cap blit so its chamfer sits bottom-right (native
// X360) instead of top-right. Body rects use "white" and are untouched.
dvar_s *menu_capflip = nullptr;
dvar_s *menu_footcap_t = nullptr; // footer chamfer: vertical flip (t-swap)
dvar_s *menu_footcap_s = nullptr; // footer chamfer: horizontal flip (s-swap)

// v67 class-menu faded row panels (native look, stage 1). GSC sets
// classmenu_panels while the class menu is open and publishes the selected
// index / row count; the DLL draws per-row gradient_fadein bars. Geometry is
// in GSC virtual 640x480 units (scaled by scaleVirtualToFull), all dvar-tunable
// so layout is a GSC redeploy, not a DLL rebuild.
dvar_s *classmenu_panels = nullptr;
dvar_s *classmenu_behind = nullptr; // v71: draw panels behind text (via cap-blit piggyback)
dvar_s *classmenu_cap = nullptr;   // v70 chamfered left cap on/off
dvar_s *classmenu_capw = nullptr;  // v70 cap width (per-mille screen W)
dvar_s *classmenu_caps = nullptr;  // v70 cap s-flip (mirror horizontally)
dvar_s *classmenu_capt = nullptr;  // v70 cap t-flip (mirror vertically)
dvar_s *classmenu_capright = nullptr; // v80 chamfer cap on the right (text) end vs left
dvar_s *classmenu_cr = nullptr;    // v70 panel red   (0-255)
dvar_s *classmenu_cg = nullptr;    // v70 panel green (0-255)
dvar_s *classmenu_cb = nullptr;    // v70 panel blue  (0-255)
dvar_s *classmenu_idx = nullptr;
dvar_s *classmenu_n = nullptr;
dvar_s *classmenu_skip = nullptr; // v187: panel index to NOT draw (the GSC spacer row); -1 = draw all
dvar_s *classmenu_sep = nullptr;
dvar_s *classmenu_seph = nullptr; // v91 separator divider thickness (480-space px)
dvar_s *classmenu_sepw = nullptr; // v91 separator divider width (pct of row width)
dvar_s *classmenu_sepa = nullptr; // v95 separator divider alpha (pct), independent of row base alpha
dvar_s *classmenu_sepfade = nullptr; // v97 separator as a faded chamfered panel (vs flat bar)
dvar_s *classmenu_sepgap = nullptr; // v101 group gap (480-space) before rows past sep, seats the divider native-style
dvar_s *classmenu_px = nullptr;
dvar_s *classmenu_pw = nullptr;
dvar_s *classmenu_py = nullptr;
dvar_s *classmenu_pitch = nullptr;
dvar_s *classmenu_ph = nullptr;
// v91: weapon-table chrome (DrawClassTable) -- per-mille geometry + effect alphas
dvar_s *ctbl_on    = nullptr;
dvar_s *ctbl_px    = nullptr;
dvar_s *ctbl_pw    = nullptr;
dvar_s *ctbl_py    = nullptr;
dvar_s *ctbl_ph    = nullptr;
dvar_s *ctbl_gap   = nullptr;
dvar_s *ctbl_gh    = nullptr;
dvar_s *ctbl_ca    = nullptr;
dvar_s *ctbl_glowa = nullptr;
dvar_s *ctbl_shada = nullptr;
dvar_s *ctbl_framea= nullptr;
dvar_s *ctbl_flip  = nullptr;
dvar_s *ctbl_gapa  = nullptr;
dvar_s *classmenu_fade = nullptr;
dvar_s *classmenu_solid = nullptr;
dvar_s *classmenu_a0 = nullptr;
dvar_s *classmenu_a1 = nullptr;

// v81 native select-button glyph probe. The GSC (A) used a binding glyph
// ([{+gostand}]) / @PLATFORM_UI_SELECTBUTTON in a hudelem -- blank pre-game
// because the binding-glyph path is wired only in the live CG input layer.
// This draws the SAME native localized glyph string via R_AddCmdDrawText (the
// DLL text path proven by the caster stat columns), bypassing that gating.
// classmenu_glyph_dump prints the resolved bytes as hex so we can read exactly
// what the glyph is and whether it resolves/renders in the dead state.
dvar_s *classmenu_glyph = nullptr;
dvar_s *classmenu_glyph_font = nullptr;
dvar_s *classmenu_glyph_x = nullptr;
dvar_s *classmenu_glyph_y = nullptr;
dvar_s *classmenu_glyph_dy = nullptr;
dvar_s *classmenu_glyph_scale = nullptr;
dvar_s *classmenu_glyph_dump = nullptr;

// v90: class-table weapon-name dvars (DLL text path; zero GSC text slots).
dvar_s *ct_name_x = nullptr;
dvar_s *ct_name_py = nullptr;
dvar_s *ct_name_sy = nullptr;
dvar_s *ct_name_scale = nullptr;
dvar_s *ct_name_font = nullptr;

// v94: class-table camo, DLL-drawn (tiled, survives strat). ct_camo is a string
// dvar (read via Dvar_GetString); these two are int knobs.
dvar_s *ct_camo_a = nullptr;
dvar_s *ct_camo_tile = nullptr;

// v15 follow-spec compass test. 0x849f4288 (per-client, stride 0x14a0) is the
// ACTIVE HUD MENU GROUP id, written by Function_821EF880 (puVar2[0x526]=group).
// Group 0 = in-game HUD (contains the compass ownerdraw), 7 = scoreboard,
// 5 = quickmessage. Follow-spectate sets group 6 (via 821EF648), and group 6
// does not contain the compass item, so it is never iterated/drawn.
dvar_s *compass_group0 = nullptr;

// v17 native follow-spec compass: draw the engine's own compass actor blips
// (both teams: friendly arrows + enemy dots) by calling Function_82322868
// directly each frame, no .ff edit and no menu.
// v24: NO LONGER inert. The draw is now triggered from the R_DrawStretchPic
// detour, piggybacking on the GSC scMap blit (see R_DrawStretchPic_Hook).
dvar_s *compass_native = nullptr;
dvar_s *compass_native_bg = nullptr;
dvar_s *compass_native_mode = nullptr;
dvar_s *compass_native_x = nullptr;
dvar_s *compass_native_y = nullptr;
dvar_s *compass_native_size = nullptr;
dvar_s *compass_native_align = nullptr;

// Native ENGINE compass suppression for the caster -- history of retired
// mechanisms (keep this; each was falsified on hardware):
//
// v120 RETIRED: zeroed cg+0x4e2d0 believing it a cg_drawCompass latch. It is
// the MASTER 2D draw latch -- killed the ENTIRE 2D HUD. Never zero 0x4e2d0.
//
// v121 RETIRED: wrote cg+0x4e508 = 1, believing the ownerdraw-dispatcher gate
// (cg+0x4e508==0)||(hudStateByte==2) was a compass-hide field. Hardware showed
// 0x4e508 is the KILLCAM/ARCHIVE-ACTIVE flag: writing it forced killcam
// presentation while spectating -- stuck KILLCAM overlay + letterbox, archived
// snapshot playback (models blink, sound lags), spectator Y view-toggle dead --
// and the compass STILL drew via the state==2 escape (killcam deliberately
// shows the killer's minimap; killcam runs hud state 2). Never write 0x4e508.
//
// v122 evidence + plan: the engine spectator full-map blits compass_map_*
// THROUGH R_DrawStretchPic (proven: our caster arrows composited into the
// engine's big map rect on screen). So the safe suppression is a material-level
// SWALLOW of the engine's map blit inside R_DrawStretchPic_Hook -- zero engine
// state writes. Blocker: the GSC scMap (caster's own map, wanted) uses the SAME
// material; the swallow must discriminate by blit RECT. v122 ships a read-only
// diagnostic (cg_speccompass_diag) that prints every compass_map blit rect
// on screen so the discriminator is built from measured numbers.
// compass_spec_hide is REGISTERED BUT INERT in v122 (GSC already sets it while
// the host casts; the v123 swallow will consume it).
dvar_s *compass_spec_hide = nullptr;
dvar_s *cg_speccompass_diag = nullptr;

// v21 caster radar dvars (DLL-draw path -- now inert, kept for the fallback).
dvar_s *caster_dots = nullptr;
dvar_s *caster_dot_size = nullptr;
dvar_s *caster_arrows = nullptr;
dvar_s *caster_font = nullptr;    // v51: stat-table font index (0-6)
dvar_s *caster_obj_size = nullptr; // v52: objective icon size, decoupled from dots
dvar_s *caster_arrow_friendly = nullptr; // v54: caster-map team arrow size
dvar_s *caster_arrow_player = nullptr;   // v54: caster-map followed-arrow size

// v23 caster radar: GSC draws, DLL publishes. events.h exposes only
// OnCG_DrawActive (3D pass) -- no 2D/HUD draw event -- and the spectate 2D HUD
// chain (8230EB50/821F1AE8/...) all open with `mfspr r12,LR; bl ...`, the
// prologue codxe's Detour mis-relocates (freeze). So the DLL cannot reach the
// 2D pass via a chain detour in plain spectate. v23 answered this by having
// GSC hudelems draw everything; v24 adds the missing piece: R_DrawStretchPic
// (0x8216BAE8) IS detour-safe (its `bl __savefpr` is instruction 6, outside
// the 4-instruction relocation window) and it runs in the spectate 2D pass --
// proven by the GSC scMap hudelem rendering there. Detouring it gives the DLL
// a 2D-pass execution point in plain spectate.
dvar_s *caster_publish = nullptr;
dvar_s *xn_fk_active = nullptr;    // v194: 1 during the round-winning final killcam (GSC publishes it)

// v194: force cg_fovscale to 1.05 for the duration of the round-winning final
// killcam, then restore the player's prior value. Edge-triggered off
// xn_fk_active (GSC-published) so the command buffer is touched only twice per
// replay, never every frame. cg_fovscale is a client render multiplier that
// applies live to the killcam POV.
static bool s_xnFkFovApplied = false;
static char s_xnFkFovPrev[32] = "1";
static void XN_ApplyFinalKillcamFov()
{
    const bool active = (xn_fk_active != nullptr && xn_fk_active->current.integer != 0);
    if (active && !s_xnFkFovApplied)
    {
        const char *cur = Dvar_GetString("cg_fovscale");
        if (cur != nullptr)
        {
            int i = 0;
            for (; i < 31 && cur[i] != '\0'; ++i) s_xnFkFovPrev[i] = cur[i];
            s_xnFkFovPrev[i] = '\0';
        }
        Cbuf_AddText(0, "cg_fovscale 1.05\n");
        s_xnFkFovApplied = true;
    }
    else if (!active && s_xnFkFovApplied)
    {
        char cmd[64];
        int o = 0; const char *pre = "cg_fovscale ";
        for (int k = 0; pre[k] != '\0'; ++k) cmd[o++] = pre[k];
        for (int k = 0; s_xnFkFovPrev[k] != '\0' && o < 60; ++k) cmd[o++] = s_xnFkFovPrev[k];
        cmd[o++] = '\n'; cmd[o] = '\0';
        Cbuf_AddText(0, cmd);
        s_xnFkFovApplied = false;
    }
}

// Announcer audio for the free-cam shoutcaster. The caster has no audio
// listener (spectatorclient -1), so GSC playSoundOnPlayers never reaches them.
// GSC (xn_caster_announce in _globallogic) sets xn_caster_snd + bumps
// xn_caster_snd_id via setdvar; the DLL reads both BY NAME (no Dvar_Register in
// the cg ctor -- codxe defers string dvars; reading by name matches the kf_*
// pattern) and plays the alias 2D via snd_playLocal (local channel, no listener).
static void XN_CasterAnnounce()
{
    static int s_lastId = 0;
    const char *ids = Dvar_GetString("xn_caster_snd_id");
    if (ids == nullptr || ids[0] == '\0')
        return;
    const int id = atoi(ids);
    if (id == 0 || id == s_lastId) // 0 = idle/reset
        return;
    s_lastId = id;
    const char *alias = Dvar_GetString("xn_caster_snd");
    if (alias == nullptr || alias[0] == '\0')
        return;
    char cmd[128];
    int o = 0;
    const char *pre = "snd_playLocal ";
    for (int k = 0; pre[k] != '\0' && o < 100; ++k)
        cmd[o++] = pre[k];
    for (int k = 0; alias[k] != '\0' && o < 125; ++k)
        cmd[o++] = alias[k];
    cmd[o++] = '\n';
    cmd[o] = '\0';
    Cbuf_AddText(0, cmd);
}

// Forward declaration: drawn from the R_DrawStretchPic detour (v24).
// v28: takes the hooked scMap blit rect (final screen coords).
static void DrawNativeSpecCompass(float bx, float by, float bw, float bh);

// ============================================================================
// v45 caster stat columns. ZERO hudelems: GSC publishes 10 pipe-separated row
// strings ("k/d/p r.rr") in caster_stats, this draws them as screen text from
// OnCG_DrawActive (the NDIAG-proven path -- renders in plain follow-spec).
// Rows 0-4 = allies column (left of screen, right of the HP bars), rows 5-9 =
// axis column (left of the right-side bars). Empty field = row hidden. GSC
// publishes "" when the shoutcaster overlay is off, which is the on/off gate.
// Positions are dvars so alignment tuning is a GSC redeploy, not a rebuild.
// Coordinate space is the R_AddCmdDrawText space (~1024x768 virtual,
// calibrated against the NDIAG line at 10,150).
// ============================================================================
// v47: frame counter (ticks in OnCG_DrawActive) + the frame the caster
// map composite last drew. Stats render only while the map is live on
// screen, so they can never outlive the overlay (the death-screen /
// gameplay leak). Declared here, above DrawCasterStats, for /W4 /WX.
static unsigned int s_frameCounter = 0;
static unsigned int s_lastMapBlitFrame = 0;

// v49: the followed client slot, published for GSC every frame
// (caster_followed; -1 = none/freelook). Backs the round-end re-follow.
dvar_s *caster_followed = nullptr;

dvar_s *caster_stats_xl = nullptr;
dvar_s *caster_stats_xr = nullptr;
dvar_s *caster_stats_y = nullptr;
dvar_s *caster_stats_dy = nullptr;
dvar_s *caster_stats_dx = nullptr;  // v55: K->D column gap (text units)
dvar_s *caster_stats_hdr = nullptr; // v55: draw the Kills/Deaths header row
dvar_s *caster_hdr_scale = nullptr; // v56: header text scale, percent
dvar_s *caster_imginfo = nullptr;   // v58: image-spec probe (donor recon)

// v130 sub-panel (CoD2-style 2nd line under each HP bar). Text via
// R_AddCmdDrawText (same phase/space as the stat columns); death graphic
// via R_DrawStretchPic in the bar detour phase. GSC publishes caster_weap /
// caster_equip / caster_rk / caster_dead; geometry via caster_panel_* (text
// space) and caster_death_* (render px). Zero GSC hudelems.
dvar_s *caster_panel = nullptr;          // master on/off (default 1)
dvar_s *caster_stats_legacy = nullptr;   // keep old standalone K/D columns (default 0)
dvar_s *caster_panel_xl = nullptr;       // allies row base x (text space)
dvar_s *caster_panel_xr = nullptr;       // axis row base x
dvar_s *caster_panel_y = nullptr;        // row 0 baseline
dvar_s *caster_panel_dy = nullptr;       // row pitch
dvar_s *caster_panel_scale = nullptr;    // text scale percent
dvar_s *caster_panel_dx_weap = nullptr;  // weapon column offset from base x
dvar_s *caster_panel_dx_rk = nullptr;    // round-kill column offset
dvar_s *caster_panel_dx_equip = nullptr; // equipment column offset
dvar_s *caster_panel_rk_xl = nullptr;    // v133 allies round-kill absolute x (0 = use offset) [unused v134]
dvar_s *caster_panel_rk_xr = nullptr;    // v133 axis round-kill absolute x (0 = use offset) [unused v134]
dvar_s *caster_panel_ax_weap = nullptr;  // v134 axis weapon offset from base (mirror allies spacing)
dvar_s *caster_panel_ax_rk = nullptr;    // v134 axis +N offset from base (weapon-first layout)
dvar_s *caster_panel_ax_kd = nullptr;    // v134 axis K/D offset from base (K/D at name edge)
dvar_s *caster_panel_ax_dy = nullptr;    // v134 axis stat-row vertical nudge (0 = same as allies)
dvar_s *caster_panel_charw = nullptr;    // v135 est char width px @ scale 1.0 (axis right-align)
dvar_s *caster_death_xl = nullptr;       // death graphic allies x (render px)
dvar_s *caster_death_xr = nullptr;       // death graphic axis right edge
dvar_s *caster_death_y = nullptr;        // death graphic row 0 top
dvar_s *caster_death_dy = nullptr;       // death graphic row pitch
dvar_s *caster_death_w = nullptr;        // death graphic width
dvar_s *caster_death_h = nullptr;        // death graphic height
dvar_s *caster_equip_xl = nullptr;       // equip icons allies x (render px)
dvar_s *caster_equip_xr = nullptr;       // equip icons axis right edge
dvar_s *caster_equip_y = nullptr;        // equip icons row 0 top
dvar_s *caster_equip_dy = nullptr;       // equip icons row pitch
dvar_s *caster_equip_w = nullptr;        // equip icon width
dvar_s *caster_equip_h = nullptr;        // equip icon height
dvar_s *caster_equip_gap = nullptr;      // gap between the two icons
dvar_s *caster_panelbg = nullptr;        // draw the sub-panel background (default 1)
dvar_s *caster_panelbg_xl = nullptr;     // bg allies x (render px)
dvar_s *caster_panelbg_xr = nullptr;     // bg axis right edge
dvar_s *caster_panelbg_y = nullptr;      // bg row 0 top
dvar_s *caster_panelbg_dy = nullptr;     // bg row pitch
dvar_s *caster_panelbg_w = nullptr;      // bg width (extend the table here)
dvar_s *caster_panelbg_h = nullptr;      // bg height
dvar_s *caster_panelbg_alpha = nullptr;  // bg opacity percent
// v132 team header (score HUD): colored bar + logo + name + score per team.
dvar_s *caster_hdr = nullptr;            // header on/off
dvar_s *caster_hdr_xl = nullptr;         // allies bar x (render px)
dvar_s *caster_hdr_xr = nullptr;         // axis bar right edge (render px)
dvar_s *caster_hdr_y = nullptr;          // bar y (render px)
dvar_s *caster_hdr_w = nullptr;          // bar width (render px)
dvar_s *caster_hdr_h = nullptr;          // bar height (render px)
dvar_s *caster_hdr_logo = nullptr;       // logo square size (render px)
dvar_s *caster_hdr_name_xl = nullptr;    // allies name x (text space)
dvar_s *caster_hdr_name_xr = nullptr;    // axis name x (text space)
dvar_s *caster_hdr_score_xl = nullptr;   // allies score x (text space)
dvar_s *caster_hdr_score_xr = nullptr;   // axis score x (text space)
dvar_s *caster_hdr_ty = nullptr;         // header text y (text space)
dvar_s *caster_hdr_tscale = nullptr;     // header text scale percent
dvar_s *caster_hdr_font = nullptr;       // header font index (0-6, own font)

// v51: selectable stat-table font. Index -> stock IW3 font asset name;
// out-of-range falls back to 0. R_RegisterFont returning null (font
// asset absent in this build) also falls back to consoleFont so the
// table never draws with a null font handle. Cache is index-keyed and
// flushed by the v46 4s tick (same never-latch rule as materials).
static const char *const kCasterFonts[7] = {
    "fonts/consoleFont",  // 0
    "fonts/smallFont",    // 1
    "fonts/normalFont",   // 2
    "fonts/boldFont",     // 3
    "fonts/objectiveFont",// 4
    "fonts/bigFont",      // 5
    "fonts/extraBigFont", // 6
};
static Font_s *s_statFont = nullptr;
static int s_statFontIdx = -1;

// v130: copy the Nth pipe-delimited field of a published caster_* string into
// out (NUL-terminated). Returns true when the field was non-empty. Shared by
// the sub-panel + death drawers so they parse identically to the stat/HP loops.
static bool CasterField(const char *s, int wantRow, char *out, int outSz)
{
    out[0] = '\0';
    if (s == nullptr)
        return false;
    int row = 0;
    const char *p = s;
    for (;;)
    {
        const char *q = p;
        while (*q != '\0' && *q != '|')
            ++q;
        if (row == wantRow)
        {
            int n = static_cast<int>(q - p);
            if (n > outSz - 1)
                n = outSz - 1;
            for (int i = 0; i < n; ++i)
                out[i] = p[i];
            out[n] = '\0';
            return n > 0;
        }
        if (*q == '\0')
            return false;
        p = q + 1;
        ++row;
    }
}

// v130: "kills<space>deaths" (the caster_stats field format) -> "kills/deaths".
static void BuildKD(char *kd_field, char *out, int outSz)
{
    out[0] = '\0';
    int sp = -1;
    for (int i = 0; kd_field[i] != '\0'; ++i)
    {
        if (kd_field[i] == ' ')
        {
            sp = i;
            break;
        }
    }
    int j = 0;
    if (sp > 0)
    {
        kd_field[sp] = '\0';
        for (int i = 0; kd_field[i] != '\0' && j < outSz - 2; ++i)
            out[j++] = kd_field[i];
        if (j < outSz - 2)
            out[j++] = '/';
        for (int i = sp + 1; kd_field[i] != '\0' && j < outSz - 1; ++i)
            out[j++] = kd_field[i];
    }
    else
    {
        for (int i = 0; kd_field[i] != '\0' && j < outSz - 1; ++i)
            out[j++] = kd_field[i];
    }
    out[j] = '\0';
}

static void DrawCasterStats()
{
    const char *s = Dvar_GetString("caster_stats");
    if (s == nullptr || *s == '\0')
        return;

    // v47: draw only while the caster map composited within the last
    // second -- stats track the overlay exactly, killing the brief leak
    // into gameplay/death screens.
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;

    // Same menu gate as the scMap blit swallow (v35): KEYCATCH_UI bit set =
    // a real engine menu is open, draw nothing over it.
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    int fidx = (caster_font != nullptr) ? caster_font->current.integer : 0;
    if (fidx < 0 || fidx > 6)
        fidx = 0;
    if (s_statFont == nullptr || fidx != s_statFontIdx)
    {
        s_statFont = R_RegisterFont(kCasterFonts[fidx]);
        if (s_statFont == nullptr)
            s_statFont = R_RegisterFont("fonts/consoleFont");
        s_statFontIdx = fidx;
    }
    if (s_statFont == nullptr)
        return;
    Font_s *statFont = s_statFont;
    static const float statCol[4] = {1.0f, 1.0f, 1.0f, 0.9f};

    const float xl = static_cast<float>(caster_stats_xl->current.integer);
    const float xr = static_cast<float>(caster_stats_xr->current.integer);
    const float y0 = static_cast<float>(caster_stats_y->current.integer);
    const float dy = static_cast<float>(caster_stats_dy->current.integer);
    const float dx = static_cast<float>(
        (caster_stats_dx != nullptr) ? caster_stats_dx->current.integer : 45);

    // v55: header one row above both columns, same x anchors as the
    // sub-fields below, so it aligns by construction. v56: full words
    // at reduced scale (caster_hdr_scale percent) so they fit the
    // column footprint without widening dx.
    if (caster_stats_hdr == nullptr || caster_stats_hdr->current.enabled)
    {
        // v57: back to K / D -- the full words clipped the right-side
        // bars (v56 RETIRED before deploy). caster_hdr_scale kept.
        char hk[8] = "K";
        char hd[8] = "D";
        const float hs = static_cast<float>(
            (caster_hdr_scale != nullptr) ? caster_hdr_scale->current.integer : 75) / 100.0f;
        const float hy = y0 - dy;
        R_AddCmdDrawText(hk, 8, statFont, xl, hy, hs, hs, 0.0f, statCol, 0);
        R_AddCmdDrawText(hd, 8, statFont, xl + dx, hy, hs, hs, 0.0f, statCol, 0);
        R_AddCmdDrawText(hk, 8, statFont, xr, hy, hs, hs, 0.0f, statCol, 0);
        R_AddCmdDrawText(hd, 8, statFont, xr + dx, hy, hs, hs, 0.0f, statCol, 0);
    }

    int row = 0;
    const char *p = s;
    while (row < 10)
    {
        // Extract field [p, q) up to '|' or end.
        const char *q = p;
        while (*q != '\0' && *q != '|')
            ++q;

        if (q > p)
        {
            char field[48];
            int n = static_cast<int>(q - p);
            if (n > 47)
                n = 47;
            for (int i = 0; i < n; ++i)
                field[i] = p[i];
            field[n] = '\0';

            const float fx = (row < 5) ? xl : xr;
            const float fy = y0 + static_cast<float>(row % 5) * dy;
            // v55: "K D" sub-columns. GSC v102 publishes the row as
            // kills + space + deaths; split and column-place both.
            int sp = -1;
            for (int i = 0; i < n; ++i)
            {
                if (field[i] == ' ')
                {
                    sp = i;
                    break;
                }
            }
            if (sp > 0)
            {
                field[sp] = '\0';
                R_AddCmdDrawText(field, 48, statFont, fx, fy, 1.0f, 1.0f, 0.0f, statCol, 0);
                R_AddCmdDrawText(field + sp + 1, 48, statFont, fx + dx, fy, 1.0f, 1.0f, 0.0f, statCol, 0);
            }
            else
            {
                R_AddCmdDrawText(field, 48, statFont, fx, fy, 1.0f, 1.0f, 0.0f, statCol, 0);
            }
        }

        if (*q == '\0')
            break;
        p = q + 1;
        ++row;
    }
}

// ============================================================================
// v130: sub-panel text row (K/D moved here + weapon + round kills + equip).
// Text path only (R_AddCmdDrawText, same phase as the stat columns). A dead
// row is skipped here -- DrawCasterDeath paints the death graphic over it.
// ============================================================================
static Font_s *s_panelFont = nullptr;
static int s_panelFontIdx = -1;

static void DrawCasterPanel()
{
    if (caster_panel != nullptr && !caster_panel->current.enabled)
        return;

    const char *weap  = Dvar_GetString("caster_weap");
    const char *rks   = Dvar_GetString("caster_rk");
    const char *dead  = Dvar_GetString("caster_dead");
    const char *stats = Dvar_GetString("caster_stats");

    // Nothing published -> overlay is off (or K/D-only build). Bail.
    if ((weap == nullptr || *weap == '\0') && (rks == nullptr || *rks == '\0'))
        return;

    // Same overlay-live + engine-menu gates as the stat table.
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    int fidx = (caster_font != nullptr) ? caster_font->current.integer : 0;
    if (fidx < 0 || fidx > 6)
        fidx = 0;
    if (s_panelFont == nullptr || fidx != s_panelFontIdx)
    {
        s_panelFont = R_RegisterFont(kCasterFonts[fidx]);
        if (s_panelFont == nullptr)
            s_panelFont = R_RegisterFont("fonts/consoleFont");
        s_panelFontIdx = fidx;
    }
    if (s_panelFont == nullptr)
        return;
    Font_s *font = s_panelFont;

    static const float white[4] = {1.0f, 1.0f, 1.0f, 0.9f};
    static const float green[4] = {0.35f, 1.0f, 0.35f, 1.0f};

    const float xl = static_cast<float>((caster_panel_xl != nullptr) ? caster_panel_xl->current.integer : 265);
    const float xr = static_cast<float>((caster_panel_xr != nullptr) ? caster_panel_xr->current.integer : 950);
    const float y0 = static_cast<float>((caster_panel_y != nullptr) ? caster_panel_y->current.integer : 430);
    const float dy = static_cast<float>((caster_panel_dy != nullptr) ? caster_panel_dy->current.integer : 27);
    const float sc = static_cast<float>((caster_panel_scale != nullptr) ? caster_panel_scale->current.integer : 90) / 100.0f;
    const float dxw = static_cast<float>((caster_panel_dx_weap != nullptr) ? caster_panel_dx_weap->current.integer : 50);
    const float dxr = static_cast<float>((caster_panel_dx_rk != nullptr) ? caster_panel_dx_rk->current.integer : 130);

    for (int row = 0; row < 10; ++row)
    {
        char dbuf[8];
        CasterField(dead, row, dbuf, sizeof(dbuf));
        if (dbuf[0] == '1')   // dead: death graphic owns this row, no text
            continue;

        char wbuf[48];
        if (!CasterField(weap, row, wbuf, sizeof(wbuf)))   // empty = no player
            continue;

        char rbuf[16];
        char sbuf[48];
        CasterField(rks, row, rbuf, sizeof(rbuf));
        CasterField(stats, row, sbuf, sizeof(sbuf));

        const float bx = (row < 5) ? xl : xr;
        const float by = y0 + static_cast<float>(row % 5) * dy;

        // v135: same structure both teams; the axis is a horizontal MIRROR of
        // allies -- left table is LEFT-anchored (flush left edge), right table
        // is RIGHT-anchored (flush right edge). Right-anchoring needs string
        // widths, estimated as length * caster_panel_charw * scale.
        //   allies:  [K/D] [+N]      [weapon]     (grows right from bx)
        //   axis:        [weapon]   [+N] [K/D]    (grows left from bx+ax_kd)
        const bool axisRow = (row >= 5);

        // Build the text first so we can measure it for right-anchoring.
        char kd[24];
        kd[0] = '\0';
        if (sbuf[0] != '\0')
            BuildKD(sbuf, kd, sizeof(kd));

        char plus[16];
        plus[0] = '\0';
        if (rbuf[0] != '\0')
        {
            int n = 0;
            while (rbuf[n] != '\0')
                ++n;
            if (n > 0 && rbuf[n - 1] == '!')
                rbuf[n - 1] = '\0';
            if (atoi(rbuf) > 0)
            {
                plus[0] = '+';
                int j = 1;
                for (int i = 0; rbuf[i] != '\0' && j < 15; ++i)
                    plus[j++] = rbuf[i];
                plus[j] = '\0';
            }
        }

        float kdx, weapx, rkx;
        if (!axisRow)
        {
            kdx   = bx;         // flush left edge (name side)
            rkx   = bx + dxr;
            weapx = bx + dxw;
        }
        else
        {
            const float axkd = static_cast<float>((caster_panel_ax_kd != nullptr) ? caster_panel_ax_kd->current.integer : 290);
            const int cwi = (caster_panel_charw != nullptr) ? caster_panel_charw->current.integer : 9;
            const float cw = static_cast<float>(cwi) * sc;   // px per char at this scale
            const float R = bx + axkd;                       // right edge (K/D ends here)
            kdx   = R - static_cast<float>(strlen(kd)) * cw;              // K/D flush right
            rkx   = (R - dxr) - static_cast<float>(strlen(plus)) * cw;    // +N mirrors allies dxr
            weapx = (R - dxw) - static_cast<float>(strlen(wbuf)) * cw;    // weapon mirrors allies dxw
        }

        // v134: optional axis-only vertical nudge (0 = same y as allies).
        float sty = by;
        if (axisRow && caster_panel_ax_dy != nullptr)
            sty += static_cast<float>(caster_panel_ax_dy->current.integer);

        if (kd[0] != '\0')
            R_AddCmdDrawText(kd, 24, font, kdx, sty, sc, sc, 0.0f, white, 0);
        R_AddCmdDrawText(wbuf, 48, font, weapx, sty, sc, sc, 0.0f, white, 0);
        if (plus[0] != '\0')
            R_AddCmdDrawText(plus, 16, font, rkx, sty, sc, sc, 0.0f, green, 0);

        // Equipment is drawn as ICONS (stretchpic) by DrawCasterEquipIcons in
        // the HP-bar render phase -- text path can't blit materials cleanly.
    }
}

// ============================================================================
// v60: DLL-drawn HP bars. GSC hudelem bars RETIRED: the +10 cap elems of
// gsc v109 overflowed the 31-slot current team-hudelem pool (red names and
// the stats publisher died mid-creation, on-box). Zero hudelems here:
// GSC publishes caster_hp (10 pipe fields, int 1-100, empty = no bar) and
// caster_bar_rgb1/rgb2 ("r g b" floats). Geometry via caster_bar_* ints
// (render pixels), set by GSC like the caster_stats_* anchors.
// Body = material "white" stretched (sharp at any width); cap = donor
// materials rank_sgt1 (right bulge, allies) / rank_rec1 (left, axis),
// drawn minified -- the codxe image_loader replaces their pixels from
// images/*.dds at map load.
dvar_s *caster_bar_xl = nullptr;   // allies bar LEFT edge
dvar_s *caster_bar_xr = nullptr;   // axis bar RIGHT edge
dvar_s *caster_bar_y = nullptr;    // row 0 top
dvar_s *caster_bar_dy = nullptr;   // row step
dvar_s *caster_bar_w = nullptr;    // full-HP bar width
dvar_s *caster_bar_h = nullptr;    // bar height
dvar_s *caster_bar_cap = nullptr;  // cap piece width

static int s_barBodyMat = 0;
static int s_capMat = 0; // v65: button_highlight_end handle for the menu cap V-flip

// v61 build fix: DrawCasterBars sits above the compass-section
// definitions it uses. Forward-declare the resolver and hoist the
// R_DrawStretchPic pointer here (single definition; the compass
// section below now only carries the documenting comment).
static int ResolveMaterialStrict(const char *name);
// R_DrawStretchPic (8216BAE8): (x,y,w,h, s0,t0,s1,t1, color, material).
typedef void (*R_DrawStretchPic_fn_t)(float, float, float, float, float, float, float, float, const float *, int);
static R_DrawStretchPic_fn_t const R_DrawStretchPic_fn =
    reinterpret_cast<R_DrawStretchPic_fn_t>(0x8216BAE8u);

static void ParseRGB(const char *s, float *out)
{
    out[0] = out[1] = out[2] = 1.0f;
    if (s == nullptr || *s == '\0')
        return;
    float v[3] = {1.0f, 1.0f, 1.0f};
    int i = 0;
    const char *p = s;
    while (i < 3 && *p != '\0')
    {
        v[i] = static_cast<float>(atof(p));
        while (*p != '\0' && *p != ' ')
            ++p;
        while (*p == ' ')
            ++p;
        ++i;
    }
    out[0] = v[0]; out[1] = v[1]; out[2] = v[2];
}

static void DrawCasterBars()
{
    const char *s = Dvar_GetString("caster_hp");
    if (s == nullptr || *s == '\0')
        return;
    // same overlay gates as the stat text (map recency + menu catcher)
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    if (s_barBodyMat == 0)
        s_barBodyMat = ResolveMaterialStrict("white");
    if (s_barBodyMat == 0)
        return;

    const float xl = static_cast<float>((caster_bar_xl != nullptr) ? caster_bar_xl->current.integer : 40);
    const float xr = static_cast<float>((caster_bar_xr != nullptr) ? caster_bar_xr->current.integer : 1240);
    const float y0 = static_cast<float>((caster_bar_y != nullptr) ? caster_bar_y->current.integer : 399);
    const float dy = static_cast<float>((caster_bar_dy != nullptr) ? caster_bar_dy->current.integer : 27);
    const float fw = static_cast<float>((caster_bar_w != nullptr) ? caster_bar_w->current.integer : 300);
    const float fh = static_cast<float>((caster_bar_h != nullptr) ? caster_bar_h->current.integer : 21);
    const float cw = static_cast<float>((caster_bar_cap != nullptr) ? caster_bar_cap->current.integer : 14);

    float col1[4]; float col2[4];
    ParseRGB(Dvar_GetString("caster_bar_rgb1"), col1);
    ParseRGB(Dvar_GetString("caster_bar_rgb2"), col2);
    col1[3] = 0.85f; col2[3] = 0.85f;

    int row = 0;
    const char *p = s;
    while (row < 10)
    {
        const char *q = p;
        while (*q != '\0' && *q != '|')
            ++q;
        if (q > p)
        {
            int hp = atoi(p);
            if (hp > 100) hp = 100;
            if (hp > 0)
            {
                const bool axis = (row >= 5);
                const float *col = axis ? col2 : col1;
                float len = fw * static_cast<float>(hp) / 100.0f;
                if (len < cw) len = cw;  // cap alone at minimum
                const float fy = y0 + static_cast<float>(row % 5) * dy;
                // v64: caps RETIRED (rounded capsule experiment abandoned
                // -- magnification/mirror churn not worth it). Plain flat
                // rectangle, "white" material, full bar length. Mirror
                // kept so each table hugs its outer edge: allies grow
                // right from xl, axis grow left from xr.
                (void)cw;
                if (!axis)
                    R_DrawStretchPic_fn(xl, fy, len, fh, 0.0f, 0.0f, 1.0f, 1.0f, col, s_barBodyMat);
                else
                    R_DrawStretchPic_fn(xr - len, fy, len, fh, 0.0f, 0.0f, 1.0f, 1.0f, col, s_barBodyMat);
            }
        }
        if (*q == '\0')
            break;
        p = q + 1;
        ++row;
    }
}

// ============================================================================
// v130: death graphic. GSC publishes caster_dead ("1" per occupied-but-dead
// row). We stretch caster_death_img over that row. Same render phase as the
// HP bars (R_DrawStretchPic in the bar detour) -- calling the stretch fn from
// the OnCG frame tick is the wrong phase (v60 lesson). Material name is a dvar
// so the caster's logo can be swapped without a rebuild; codxe image_loader
// can also repaint a donor material from images/<name>.dds at map load.
// ============================================================================
static int s_deathMat = 0;
static char s_deathMatName[64] = {0};

static void DrawCasterDeath()
{
    const char *dead = Dvar_GetString("caster_dead");
    if (dead == nullptr || *dead == '\0')
        return;
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    const char *name = Dvar_GetString("caster_death_img");
    if (name == nullptr || *name == '\0')
        return;
    // Resolve + cache; re-resolve when the name changes (never-latch, same rule
    // as the bar/compass materials).
    if (s_deathMat == 0 || strcmp(name, s_deathMatName) != 0)
    {
        s_deathMat = ResolveMaterialStrict(name);
        int i = 0;
        for (; name[i] != '\0' && i < 63; ++i)
            s_deathMatName[i] = name[i];
        s_deathMatName[i] = '\0';
    }
    if (s_deathMat == 0)
        return;

    const float xl = static_cast<float>((caster_death_xl != nullptr) ? caster_death_xl->current.integer : 40);
    const float xr = static_cast<float>((caster_death_xr != nullptr) ? caster_death_xr->current.integer : 1240);
    const float y0 = static_cast<float>((caster_death_y != nullptr) ? caster_death_y->current.integer : 399);
    const float dy = static_cast<float>((caster_death_dy != nullptr) ? caster_death_dy->current.integer : 27);
    const float w  = static_cast<float>((caster_death_w != nullptr) ? caster_death_w->current.integer : 24);
    const float h  = static_cast<float>((caster_death_h != nullptr) ? caster_death_h->current.integer : 21);

    static const float col[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    for (int row = 0; row < 10; ++row)
    {
        char dbuf[8];
        CasterField(dead, row, dbuf, sizeof(dbuf));
        if (dbuf[0] != '1')
            continue;
        const bool axis = (row >= 5);
        const float fy = y0 + static_cast<float>(row % 5) * dy;
        const float fx = axis ? (xr - w) : xl;
        R_DrawStretchPic_fn(fx, fy, w, h, 0.0f, 0.0f, 1.0f, 1.0f, col, s_deathMat);
    }
}

// ============================================================================
// v130: equipment icons. GSC publishes caster_equip = "frag,<tactical>" per
// row. Each token maps to a material dvar (caster_icon_frag / _flash / _smoke)
// so the exact icon assets are set/overridable in-game with no rebuild. Drawn
// as stretchpic in the HP-bar render phase (text path can't blit materials).
// A wrong or absent material name draws nothing (ResolveMaterialStrict no-ops).
// ============================================================================
struct EquipIcon
{
    const char *tok;
    const char *dvar;
    int mat;
    char name[64];
};
static EquipIcon s_equipIcons[3] = {
    {"frag", "caster_icon_frag", 0, {0}},
    {"flash", "caster_icon_flash", 0, {0}},
    {"smoke", "caster_icon_smoke", 0, {0}},
};

static int ResolveEquipIcon(const char *tok)
{
    for (int i = 0; i < 3; ++i)
    {
        if (strcmp(tok, s_equipIcons[i].tok) != 0)
            continue;
        const char *name = Dvar_GetString(s_equipIcons[i].dvar);
        if (name == nullptr || *name == '\0')
            return 0;
        if (s_equipIcons[i].mat == 0 || strcmp(name, s_equipIcons[i].name) != 0)
        {
            s_equipIcons[i].mat = ResolveMaterialStrict(name);
            int j = 0;
            for (; name[j] != '\0' && j < 63; ++j)
                s_equipIcons[i].name[j] = name[j];
            s_equipIcons[i].name[j] = '\0';
        }
        return s_equipIcons[i].mat;
    }
    return 0;
}

static void DrawCasterEquipIcons()
{
    const char *equip = Dvar_GetString("caster_equip");
    if (equip == nullptr || *equip == '\0')
        return;
    const char *dead = Dvar_GetString("caster_dead");
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    const float xl  = static_cast<float>((caster_equip_xl != nullptr) ? caster_equip_xl->current.integer : 350);
    const float xr  = static_cast<float>((caster_equip_xr != nullptr) ? caster_equip_xr->current.integer : 930);
    const float y0  = static_cast<float>((caster_equip_y != nullptr) ? caster_equip_y->current.integer : 399);
    const float dy  = static_cast<float>((caster_equip_dy != nullptr) ? caster_equip_dy->current.integer : 27);
    const float w   = static_cast<float>((caster_equip_w != nullptr) ? caster_equip_w->current.integer : 18);
    const float h   = static_cast<float>((caster_equip_h != nullptr) ? caster_equip_h->current.integer : 18);
    const float gap = static_cast<float>((caster_equip_gap != nullptr) ? caster_equip_gap->current.integer : 22);

    static const float col[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    for (int row = 0; row < 10; ++row)
    {
        char dbuf[8];
        CasterField(dead, row, dbuf, sizeof(dbuf));
        if (dbuf[0] == '1')   // dead row -> death graphic owns it, no icons
            continue;
        char ebuf[48];
        if (!CasterField(equip, row, ebuf, sizeof(ebuf)))
            continue;

        const bool axis = (row >= 5);
        const float fy = y0 + static_cast<float>(row % 5) * dy;

        // Comma-separated tokens; each drawn token advances the icon slot.
        int slot = 0;
        char tok[24];
        int ti = 0;
        for (int i = 0;; ++i)
        {
            const char c = ebuf[i];
            if (c != ',' && c != '\0')
            {
                if (ti < 23)
                    tok[ti++] = c;
                continue;
            }
            tok[ti] = '\0';
            if (ti > 0)
            {
                const int mat = ResolveEquipIcon(tok);
                if (mat != 0)
                {
                    // allies grow right from xl, axis grow left from xr
                    const float fx = axis ? (xr - static_cast<float>(slot) * gap - w)
                                          : (xl + static_cast<float>(slot) * gap);
                    R_DrawStretchPic_fn(fx, fy, w, h, 0.0f, 0.0f, 1.0f, 1.0f, col, mat);
                }
                ++slot;
            }
            ti = 0;
            if (c == '\0')
                break;
        }
    }
}

// ============================================================================
// v131: sub-panel background -- a black, semi-transparent row strip under the
// HP bar, behind the panel text. Drawn in the stretchpic phase so the OnCG
// panel text lands on top. One strip per occupied row (alive HP or dead).
// Width is caster_panelbg_w -- extend the table row here (not by scaling).
// ============================================================================
static void DrawCasterPanelBG()
{
    if (caster_panelbg != nullptr && !caster_panelbg->current.enabled)
        return;
    const char *hp = Dvar_GetString("caster_hp");
    const char *dead = Dvar_GetString("caster_dead");
    if ((hp == nullptr || *hp == '\0') && (dead == nullptr || *dead == '\0'))
        return;
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    if (s_barBodyMat == 0)
        s_barBodyMat = ResolveMaterialStrict("white");
    if (s_barBodyMat == 0)
        return;

    const float xl = static_cast<float>((caster_panelbg_xl != nullptr) ? caster_panelbg_xl->current.integer : 40);
    const float xr = static_cast<float>((caster_panelbg_xr != nullptr) ? caster_panelbg_xr->current.integer : 1240);
    const float y0 = static_cast<float>((caster_panelbg_y != nullptr) ? caster_panelbg_y->current.integer : 420);
    const float dy = static_cast<float>((caster_panelbg_dy != nullptr) ? caster_panelbg_dy->current.integer : 27);
    const float w  = static_cast<float>((caster_panelbg_w != nullptr) ? caster_panelbg_w->current.integer : 300);
    const float h  = static_cast<float>((caster_panelbg_h != nullptr) ? caster_panelbg_h->current.integer : 20);
    const float a  = static_cast<float>((caster_panelbg_alpha != nullptr) ? caster_panelbg_alpha->current.integer : 50) / 100.0f;

    const float col[4] = {0.0f, 0.0f, 0.0f, a};
    for (int row = 0; row < 10; ++row)
    {
        char hb[8];
        char db[8];
        bool occ = CasterField(hp, row, hb, sizeof(hb));
        if (!occ)
        {
            CasterField(dead, row, db, sizeof(db));
            occ = (db[0] == '1');
        }
        if (!occ)
            continue;
        const bool axis = (row >= 5);
        const float fy = y0 + static_cast<float>(row % 5) * dy;
        const float fx = axis ? (xr - w) : xl;
        R_DrawStretchPic_fn(fx, fy, w, h, 0.0f, 0.0f, 1.0f, 1.0f, col, s_barBodyMat);
    }
}

// ============================================================================
// v132: team header (score HUD). Colored bar + team logo per side (stretchpic),
// team name + round score (text). GSC publishes caster_t1/2_name + _score; the
// logo material is a dvar (caster_t1/2_logo) like the death icon. Zero slots.
// ============================================================================
static int s_hdrLogoMat[2] = {0, 0};
static char s_hdrLogoName[2][64] = {{0}, {0}};
static Font_s *s_hdrFont = nullptr;
static int s_hdrFontIdx = -1;

static int ResolveHdrLogo(int idx, const char *dvarName)
{
    const char *name = Dvar_GetString(dvarName);
    if (name == nullptr || *name == '\0')
        return 0;
    if (s_hdrLogoMat[idx] == 0 || strcmp(name, s_hdrLogoName[idx]) != 0)
    {
        s_hdrLogoMat[idx] = ResolveMaterialStrict(name);
        int j = 0;
        for (; name[j] != '\0' && j < 63; ++j)
            s_hdrLogoName[idx][j] = name[j];
        s_hdrLogoName[idx][j] = '\0';
    }
    return s_hdrLogoMat[idx];
}

static void DrawCasterTeamHeaderBG()
{
    if (caster_hdr != nullptr && !caster_hdr->current.enabled)
        return;
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;
    if (s_barBodyMat == 0)
        s_barBodyMat = ResolveMaterialStrict("white");
    if (s_barBodyMat == 0)
        return;

    const float xl = static_cast<float>((caster_hdr_xl != nullptr) ? caster_hdr_xl->current.integer : 40);
    const float xr = static_cast<float>((caster_hdr_xr != nullptr) ? caster_hdr_xr->current.integer : 1240);
    const float y  = static_cast<float>((caster_hdr_y != nullptr) ? caster_hdr_y->current.integer : 190);
    const float w  = static_cast<float>((caster_hdr_w != nullptr) ? caster_hdr_w->current.integer : 300);
    const float h  = static_cast<float>((caster_hdr_h != nullptr) ? caster_hdr_h->current.integer : 26);
    const float lg = static_cast<float>((caster_hdr_logo != nullptr) ? caster_hdr_logo->current.integer : 22);

    float c1[4];
    float c2[4];
    ParseRGB(Dvar_GetString("caster_bar_rgb1"), c1);
    ParseRGB(Dvar_GetString("caster_bar_rgb2"), c2);
    c1[3] = 1.0f;
    c2[3] = 1.0f;

    R_DrawStretchPic_fn(xl, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, c1, s_barBodyMat);
    R_DrawStretchPic_fn(xr - w, y, w, h, 0.0f, 0.0f, 1.0f, 1.0f, c2, s_barBodyMat);

    static const float wcol[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const float ly = y + (h - lg) * 0.5f;
    const int m1 = ResolveHdrLogo(0, "caster_t1_logo");
    if (m1 != 0)
        R_DrawStretchPic_fn(xl + 3.0f, ly, lg, lg, 0.0f, 0.0f, 1.0f, 1.0f, wcol, m1);
    const int m2 = ResolveHdrLogo(1, "caster_t2_logo");
    if (m2 != 0)
        R_DrawStretchPic_fn(xr - 3.0f - lg, ly, lg, lg, 0.0f, 0.0f, 1.0f, 1.0f, wcol, m2);
}

static void DrawCasterTeamHeaderText()
{
    if (caster_hdr != nullptr && !caster_hdr->current.enabled)
        return;
    if (s_frameCounter - s_lastMapBlitFrame > 60u)
        return;
    const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
    if ((catchers & 0x10u) != 0)
        return;

    int fidx = (caster_hdr_font != nullptr) ? caster_hdr_font->current.integer : 5;
    if (fidx < 0 || fidx > 6)
        fidx = 5;
    if (s_hdrFont == nullptr || fidx != s_hdrFontIdx)
    {
        s_hdrFont = R_RegisterFont(kCasterFonts[fidx]);
        if (s_hdrFont == nullptr)
            s_hdrFont = R_RegisterFont("fonts/bigFont");
        s_hdrFontIdx = fidx;
    }
    if (s_hdrFont == nullptr)
        return;
    Font_s *font = s_hdrFont;

    static const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    const float ty  = static_cast<float>((caster_hdr_ty != nullptr) ? caster_hdr_ty->current.integer : 195);
    const float sc  = static_cast<float>((caster_hdr_tscale != nullptr) ? caster_hdr_tscale->current.integer : 130) / 100.0f;
    const float nxl = static_cast<float>((caster_hdr_name_xl != nullptr) ? caster_hdr_name_xl->current.integer : 120);
    const float nxr = static_cast<float>((caster_hdr_name_xr != nullptr) ? caster_hdr_name_xr->current.integer : 820);
    const float sxl = static_cast<float>((caster_hdr_score_xl != nullptr) ? caster_hdr_score_xl->current.integer : 70);
    const float sxr = static_cast<float>((caster_hdr_score_xr != nullptr) ? caster_hdr_score_xr->current.integer : 1000);

    const char *n1 = Dvar_GetString("caster_t1_name");
    if (n1 != nullptr && *n1 != '\0')
        R_AddCmdDrawText(n1, 48, font, nxl, ty, sc, sc, 0.0f, white, 0);
    const char *n2 = Dvar_GetString("caster_t2_name");
    if (n2 != nullptr && *n2 != '\0')
        R_AddCmdDrawText(n2, 48, font, nxr, ty, sc, sc, 0.0f, white, 0);
    const char *v1 = Dvar_GetString("caster_t1_score");
    if (v1 != nullptr && *v1 != '\0')
        R_AddCmdDrawText(v1, 16, font, sxl, ty, sc, sc, 0.0f, white, 0);
    const char *v2 = Dvar_GetString("caster_t2_score");
    if (v2 != nullptr && *v2 != '\0')
        R_AddCmdDrawText(v2, 16, font, sxr, ty, sc, sc, 0.0f, white, 0);
}

Detour BG_CalculateWeaponPosition_IdleAngles_Detour;

void BG_CalculateWeaponPosition_IdleAngles_Hook(weaponState_t *ws, float *angles)
{
    if (!bg_bobIdle->current.enabled)
        return;

    BG_CalculateWeaponPosition_IdleAngles_Detour.GetOriginal<decltype(BG_CalculateWeaponPosition_IdleAngles)>()(ws,
                                                                                                                angles);
}

Detour BG_CalculateView_IdleAngles_Detour;

void BG_CalculateView_IdleAngles_Hook(viewState_t *vs, float *angles)
{
    if (!bg_bobIdle->current.enabled)
        return;

    BG_CalculateView_IdleAngles_Detour.GetOriginal<decltype(BG_CalculateView_IdleAngles)>()(vs, angles);
}

Detour R_DrawAllDynEnt_Detour;

void R_DrawAllDynEnt_Hook(const GfxViewInfo *viewInfo)
{
    if (Dvar_GetBool("r_drawDynEnts"))
        R_DrawAllDynEnt_Detour.GetOriginal<decltype(R_DrawAllDynEnt)>()(viewInfo);
}

// --- Muzzle flash suppression via weapon-def field nulling ------------------
//
// CG_AddViewModelWeapon (0x82317880) plays the first-person muzzle flash by
// reading weaponDef->viewFlashEffect (weaponDef + 0x164) every frame and only
// playing it when the handle is non-zero:
//
//     iVar1 = (&bg_weaponDefs)[ent->weaponIndex];   // 0x823B9F60[idx]
//     if (*(uint *)(iVar1 + 0x164) != 0)
//         CG_PlayEffect(..., *(uint *)(iVar1 + 0x164));
//
// So zeroing that field for every loaded weapon suppresses the flash with no
// code patching. This is a DATA write (the field is read fresh each frame), so
// Xenia's translated-code cache is irrelevant - unlike a runtime .text patch,
// it takes effect immediately. The generic effect-play function (0x8230A110)
// also no-ops on a null handle, confirming this is safe.
//
// Detouring CG_AddViewModelWeapon directly is NOT an option: its prologue is
// `mfspr r12,LR; bl __savegprlr; ...`, and codxe's Detour mis-relocates that
// `bl` into the trampoline, which freezes the game.

#define BG_WEAPONDEFS_ARRAY 0x823B9F60u // array of weaponDef* indexed by weapon index
#define BG_NUMWEAPONS_ADDR 0x85027498u  // highest valid weapon index (weapon count)
#define WEAPONDEF_VIEWFLASH          0x14Cu // viewFlashEffect (1st-person muzzle flash). SCAN-CONFIRMED:
                                            // weaponDef+0x14C holds 0x826388CC = muzzleflashes/ak47_flash_view.
                                            // The old 0x164 was wrong by 0x18 -- an empty slot -- which is why
                                            // six sessions of nulling it never touched the flame.
#define WEAPONDEF_WORLDFLASH         0x150u // worldFlashEffect (3rd-person). SCAN-CONFIRMED: weaponDef+0x150
                                            // holds 0x82636C8C = muzzleflashes/ak47_flash_wv. First two slots
                                            // of the FX block; viewShellEject/worldShellEject at 0x154/0x158
                                            // are left untouched so shells stay (PC ProMod parity).
// Nulls 0x14C (viewFlash = the firing flame) + 0x150 (worldFlash, 3rd-person). Block starts at 0x14C;
// 0x154/0x158 (shell eject) stay untouched -- PC ProMod keeps shell eject FX active. This IS the firing
// glow: PC blanking viewFlashEffect removes it, and that file field maps to runtime 0x14C.

static const unsigned int MAX_TRACKED_WEAPONS = 2048;
static const unsigned int MUZZLE_FX_FIELD_COUNT = 2;
static const unsigned int s_muzzleFxOffsets[MUZZLE_FX_FIELD_COUNT] =
{
    WEAPONDEF_VIEWFLASH,
    WEAPONDEF_WORLDFLASH
};
static unsigned int s_savedMuzzleFx[MAX_TRACKED_WEAPONS][MUZZLE_FX_FIELD_COUNT];
static bool s_savedMuzzleFxValid[MAX_TRACKED_WEAPONS][MUZZLE_FX_FIELD_COUNT];
static bool s_muzzleApplied = false;

// ---------------------------------------------------------------------------
// FX spawn logger (diagnostic, build v106). Walks the local client's active
// effect-instance pool every frame and DbgPrints the NAME of each distinct
// FxEffectDef that has spawned, once. Lets us read the firing-glow effect's
// real name out of xenia.log after a single shot, instead of guessing draw
// calls. Safe by construction: it indexes only through the engine's own handle
// table (every instance address is one the engine itself produced) and range-
// guards every pointer dereference. Remove once the glow effect is identified.
//
// Memory model (TU4, derived from Function_82290B10):
//   fxCtxBase = deref 0x82725F5C             per-client FX context array
//   fxClient  = fxCtxBase + client*0xA60     client 0 = local player
//   poolBase  = deref fxClient + 0x170       effect-instance pool
//   handleTbl = fxClient + 0x1BC             1024 ushort slot ids
//   inst      = poolBase + slotId*4          0x80-byte instance
//   inst+0x00 = FxEffectDef*                 def name lives at def+0
//   inst+0x04 = state, bit 0x20000000 = allocated
static char s_fxSeen[256][64];
static unsigned int s_fxSeenCount = 0;
static bool s_fxLogBanner = false;

static bool FxNameSeen(const char *nm)
{
    for (unsigned int i = 0; i < s_fxSeenCount; ++i)
        if (strcmp(s_fxSeen[i], nm) == 0)
            return true;
    return false;
}

static inline bool FxPtrSane(unsigned int p)
{
    // Xbox 360 title heap (~0x40000000) through image/physical, below GPU MMIO.
    return p >= 0x40000000u && p < 0xC0000000u && (p & 3u) == 0u;
}

static unsigned int FxReadName(unsigned int def, char *buf /*[64]*/)
{
    if (!FxPtrSane(def))
        return 0;
    const unsigned int namePtr = *reinterpret_cast<volatile unsigned int *>(def + 0x0u);
    if (!FxPtrSane(namePtr))
        return 0;
    const char *const nm = reinterpret_cast<const char *>(namePtr);
    unsigned int k = 0;
    for (; k < 63u; ++k)
    {
        const char c = nm[k];
        if (c == '\0')
            break;
        if (c < 0x20 || c > 0x7E)
            return 0; // non-printable -> reject
        buf[k] = c;
    }
    buf[k] = '\0';
    return k;
}

static unsigned int s_fxLastDef[4][1024];

static void LogActiveFxEffects()
{
    if (!s_fxLogBanner)
    {
        DbgPrint("[FXLOG] def-change tracker armed (build v114)\n");
        s_fxLogBanner = true;
    }

    // Diagnostic only. The pool walk derefs transient FX def/name pointers; under
    // heavy FX churn (a kill, explosions, penetration) a half-initialized slot can
    // fault and hang Xenia. OFF in normal play -- walk only when diagnosing.
    if (cg_fxkill == nullptr || cg_fxkill->current.integer <= 0)
        return;

    const unsigned int fxCtxBase = *reinterpret_cast<volatile unsigned int *>(0x82725F5Cu);
    if (!FxPtrSane(fxCtxBase))
        return;

    // One-time: name the def that the freed slots point at + first 16 slot names.
    static bool s_fxDump = false;
    if (!s_fxDump)
    {
        const unsigned int poolBase0 =
            *reinterpret_cast<volatile unsigned int *>(fxCtxBase + 0x170u);
        DbgPrint("[FXLOG] fxCtxBase=0x%08X poolBase0=0x%08X\n", fxCtxBase, poolBase0);
        char nb[64];
        if (FxReadName(0x82637FACu, nb))
            DbgPrint("[FXLOG] freedDef 0x82637FAC name='%s'\n", nb);
        else
            DbgPrint("[FXLOG] freedDef 0x82637FAC name=<unreadable>\n");

        // Raw FxEffectDef byte dump (8 words) for known defs. Reveals the real
        // layout (which word is the element count) and whether toml patches landed.
        // _PATCHED = currently zeroed by the clean toml; _ref = untouched reference.
        {
            static const unsigned int s_dumpDefs[5] =
            {
                0x8263746Cu, // impacts/large_plaster_1   (PATCHED)
                0x826373CCu, // impacts/large_glass        (ref, untouched)
                0x826388CCu, // muzzleflashes/ak47_flash_view (view, untouched)
                0x82636C8Cu, // muzzleflashes/ak47_flash_wv   (world, untouched)
                0x826370CCu  // impacts/exit_tracer        (PATCHED)
            };
            for (unsigned int q = 0; q < 5u; ++q)
            {
                const unsigned int d = s_dumpDefs[q];
                char dn[64];
                FxReadName(d, dn);
                const volatile unsigned int *w =
                    reinterpret_cast<volatile unsigned int *>(d);
                DbgPrint("[FXLOG] DEF 0x%08X '%s' w=[%08X %08X %08X %08X %08X %08X %08X %08X]\n",
                         d, dn, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            }
        }
        if (FxPtrSane(poolBase0))
            for (unsigned int i = 0; i < 16u; ++i)
            {
                const unsigned int inst = poolBase0 + i * 0x80u;
                const unsigned int d = *reinterpret_cast<volatile unsigned int *>(inst + 0x0u);
                const unsigned int s = *reinterpret_cast<volatile unsigned int *>(inst + 0x4u);
                char nb2[64];
                const unsigned int got = FxReadName(d, nb2);
                DbgPrint("[FXLOG] slot i=%u def=0x%08X state=0x%08X name='%s'\n",
                         i, d, s, got ? nb2 : "?");
            }
        s_fxDump = true;
    }

    // Def-change tracker across the 4 local-client FX contexts. Logs any def
    // that newly appears in a slot -> catches every spawn the instant it lands.
    for (unsigned int c = 0; c < 4u; ++c)
    {
        const unsigned int fxClient = fxCtxBase + c * 0xA60u;
        const unsigned int poolBase =
            *reinterpret_cast<volatile unsigned int *>(fxClient + 0x170u);
        if (!FxPtrSane(poolBase))
            continue;

        for (unsigned int n = 0; n < 1024u; ++n)
        {
            const unsigned int inst = poolBase + n * 0x80u;
            const unsigned int def = *reinterpret_cast<volatile unsigned int *>(inst + 0x0u);
            if (def == s_fxLastDef[c][n])
                continue;
            s_fxLastDef[c][n] = def;

            char buf[64];
            if (FxReadName(def, buf) == 0u)
                continue;
            if (FxNameSeen(buf))
                continue;
            if (s_fxSeenCount < 256u)
            {
                unsigned int m = 0;
                for (; m < 63u && buf[m] != '\0'; ++m)
                    s_fxSeen[s_fxSeenCount][m] = buf[m];
                s_fxSeen[s_fxSeenCount][m] = '\0';
                ++s_fxSeenCount;
            }
            DbgPrint("[FXLOG] spawn '%s' def=0x%08X client=%u slot=%u\n", buf, def, c, n);
        }
    }
}

// ---------------------------------------------------------------------------
// FX despawn test (build v111). Clears the ALLOCATED bit (0x20000000) at
// inst+0x04 for every pool instance whose def is in the active group, each
// frame. If the 0x80 instance pool drives rendering, the group vanishes.
//
// Auto-cycles the group every ~4s so no console/dvar is needed: hold fire and
// read the on-screen label; when the glow blinks off, that label is the answer.
// "off" is one of the phases so the glow visibly returns as a control.
// Manual override: set cg_fxkill 1/2/3 to lock a group (0 = auto-cycle).
static void FxKillPass()
{
    static const unsigned int kFxImpacts[] = {
        0x8263746Cu, 0x826375ECu, 0x8263738Cu, 0x8263752Cu, 0x8263736Cu,
        0x8263750Cu, 0x826374ECu, 0x8263764Cu, 0x82636D8Cu, 0x826370ECu,
        0x8263748Cu, 0x8263702Cu, 0x826372ACu, 0x826373CCu, 0x8263756Cu,
        0x8263742Cu, 0x826375ACu, 0x8263706Cu, 0x82636DACu, 0x826373ACu,
        0x826374CCu, 0x8263744Cu
    };
    static const unsigned int kFxFlashes[] = {
        0x826388CCu, 0x8263888Cu, 0x826388ACu, 0x8263844Cu,
        0x82636C8Cu, 0x82636C2Cu, 0x82636C4Cu, 0x82636C6Cu
    };
    static const unsigned int kFxTracer[] = { 0x826370CCu };

    // OFF BY DEFAULT. cg_fxkill 0 = fully off: no pool walk, no bit-clear, no
    // label -- normal play never touches FX state (the v111 freeze was this
    // pass auto-cycling and clearing the allocator bit under heavy load).
    //   1/2/3 = lock impacts/flashes/tracer ; 9 = auto-cycle. Both LIGHT-LOAD
    //   test only -- the bit-clear still races the FX allocator under combat.
    const int v = (cg_fxkill != nullptr) ? cg_fxkill->current.integer : 0;
    if (v <= 0)
        return;

    int mode;
    if (v == 9)
    {
        static unsigned int s_tick = 0;
        ++s_tick;
        mode = static_cast<int>((s_tick / 240u) & 3u); // 0,1,2,3 repeating
    }
    else
    {
        mode = v; // 1/2/3 = lock that group
    }

    const char *label;
    const unsigned int *grp = nullptr;
    unsigned int grpN = 0;
    switch (mode)
    {
    case 1:  grp = kFxImpacts; grpN = sizeof(kFxImpacts)/sizeof(kFxImpacts[0]); label = "FXKILL 1: IMPACTS"; break;
    case 2:  grp = kFxFlashes; grpN = sizeof(kFxFlashes)/sizeof(kFxFlashes[0]); label = "FXKILL 2: MUZZLE FLASH"; break;
    case 3:  grp = kFxTracer;  grpN = sizeof(kFxTracer)/sizeof(kFxTracer[0]);  label = "FXKILL 3: TRACER"; break;
    default: grp = nullptr; grpN = 0; label = "FXKILL 0: OFF (control)"; break;
    }

    // On-screen label so the user can read the active phase while firing.
    {
        static Font_s *fkf = R_RegisterFont("fonts/consoleFont");
        static const float yel[4] = {1.0f, 0.85f, 0.1f, 1.0f};
        static const float gry[4] = {0.6f, 0.6f, 0.6f, 1.0f};
        R_AddCmdDrawText(label, 48, fkf, 360.0f, 70.0f, 1.4f, 1.4f, 0.0f,
                         (mode == 0) ? gry : yel, 0);
    }

    if (grpN == 0)
        return;

    const unsigned int fxCtxBase = *reinterpret_cast<volatile unsigned int *>(0x82725F5Cu);
    if (!FxPtrSane(fxCtxBase))
        return;

    unsigned int killed = 0;
    for (unsigned int c = 0; c < 4u; ++c)
    {
        const unsigned int fxClient = fxCtxBase + c * 0xA60u;
        const unsigned int poolBase =
            *reinterpret_cast<volatile unsigned int *>(fxClient + 0x170u);
        if (!FxPtrSane(poolBase))
            continue;
        for (unsigned int n = 0; n < 1024u; ++n)
        {
            const unsigned int inst = poolBase + n * 0x80u;
            const unsigned int def = *reinterpret_cast<volatile unsigned int *>(inst + 0x0u);
            unsigned int hit = 0;
            for (unsigned int k = 0; k < grpN; ++k)
                if (def == grp[k]) { hit = 1; break; }
            if (!hit)
                continue;
            volatile unsigned int *st = reinterpret_cast<volatile unsigned int *>(inst + 0x4u);
            if ((*st & 0x20000000u) != 0u)
            {
                *st &= ~0x20000000u;
                ++killed;
            }
        }
    }

    static int s_lastMode = -1;
    if (mode != s_lastMode)
    {
        DbgPrint("[FXKILL] phase mode=%d (%s)\n", mode, label);
        s_lastMode = mode;
    }
    if (killed != 0u)
        DbgPrint("[FXKILL] mode=%d cleared %u instance(s)\n", mode, killed);
}

static void ApplyMuzzleFlashState()
{
    const bool want = (cg_no_muzzleflash != nullptr) && cg_no_muzzleflash->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        // Index 0 is the "none" weapon; valid weapons are 1..count.
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            for (unsigned int f = 0; f < MUZZLE_FX_FIELD_COUNT; ++f)
            {
                volatile unsigned int *field = reinterpret_cast<volatile unsigned int *>(wd + s_muzzleFxOffsets[f]);
                if (*field == 0)
                    continue;

                // Save the original the first time we see a non-zero handle for
                // this slot/field (also re-catches freshly precached defs after a
                // map change); steady state is read-only.
                if (!s_savedMuzzleFxValid[i][f])
                {
                    s_savedMuzzleFx[i][f] = *field;
                    s_savedMuzzleFxValid[i][f] = true;
                }
                *field = 0;
            }
        }
        s_muzzleApplied = true;
    }
    else if (s_muzzleApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];

            for (unsigned int f = 0; f < MUZZLE_FX_FIELD_COUNT; ++f)
            {
                if (!s_savedMuzzleFxValid[i][f])
                    continue;

                if (wd != 0)
                    *reinterpret_cast<volatile unsigned int *>(wd + s_muzzleFxOffsets[f]) = s_savedMuzzleFx[i][f];

                s_savedMuzzleFxValid[i][f] = false;
            }
        }
        s_muzzleApplied = false;
    }
}

// --- Gun firing smoke/glow suppression via weapon-def field nulling ----------
//
// Separate from the muzzle FLASH (0x164). CG_AddViewModelWeapon (0x82317880)
// plays a SECOND first-person weapon effect from weaponDef + 0x6a8, started once
// per equip (latched by a cg flag at +0x1b6) and spawned via Function_82312428 ->
// Function_82291098 (the effect-spawn path). A persistent view-model effect
// started on equip is the profile of the barrel-smoke / firing-glow that PC
// ProMod removes -- and which nulling viewFlash (0x164) did NOT remove in-game,
// proving the smoke is this separate field, not the flash.
//
// Safe by the same logic as the flash null: the engine guards the play call with
//   if (*(int *)(wd + 0x6a8) != 0)
// so zeroing the field makes the engine skip the effect entirely (no null deref).
// Own dvar so it toggles independently of cg_no_muzzleflash. Save/restore mirrors
// the others. EXPERIMENTAL: 0x6a8 is binary-located but its GDT name is unconfirmed;
// the in-game result on cg_no_gunsmoke 1 is the test.

#define WEAPONDEF_VIEWEFFECT_6A8 0x6A8u // 2nd 1st-person view-model effect (smoke/glow candidate)

static unsigned int s_savedGunSmoke[MAX_TRACKED_WEAPONS];
static bool s_savedGunSmokeValid[MAX_TRACKED_WEAPONS];
static bool s_gunSmokeApplied = false;

static void ApplyGunSmokeState()
{
    const bool want = (cg_no_gunsmoke != nullptr) && cg_no_gunsmoke->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            volatile unsigned int *field = reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_VIEWEFFECT_6A8);
            if (*field != 0)
            {
                if (!s_savedGunSmokeValid[i])
                {
                    s_savedGunSmoke[i] = *field;
                    s_savedGunSmokeValid[i] = true;
                }
                *field = 0;
            }
        }
        s_gunSmokeApplied = true;
    }
    else if (s_gunSmokeApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedGunSmokeValid[i])
                continue;

            const unsigned int wd = defs[i];
            if (wd != 0)
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_VIEWEFFECT_6A8) = s_savedGunSmoke[i];

            s_savedGunSmokeValid[i] = false;
        }
        s_gunSmokeApplied = false;
    }
}

// --- ADS bob suppression via weapon-def field nulling -----------------------
//
// The scoped weapon bob that slides the view side-to-side AND rolls it when you
// strafe is driven by two stock weaponDef fields, read fresh each frame by the
// engine's view-bob functions and clamped by hardcoded constants -- NOT by
// bg_bobMax (which only gates the HIP camera bob, never the scope):
//
//   adsViewBobMult (weaponDef + 0x44C) -- Function_8232DE68; pitch+yaw. The
//       function early-outs when this field is 0, so 0 removes that bob.
//   adsBobFactor   (weaponDef + 0x448) -- Function_8232DF88; pitch+yaw+ROLL.
//       At full ADS its contribution scales to 0 when this field is 0. This is
//       the one that rolls the scope on strafe.
//
// Same data-null technique as the muzzle-flash nuller above: a write to a
// struct the engine re-reads every frame, so no .text patch and Xenia's
// translated-code cache is irrelevant. Mirrors the save/restore so toggling
// cg_steady_ads off (or unloading the DLL) puts the originals back.
//
// Applies to ALL weapons (the muzzle nuller does too) -- comp-correct for
// ProMod. To restrict to snipers, gate on szInternalName (weaponDef + 0x0):
// read const char *name = *(const char *const volatile *)(wd) and `continue`
// unless it is m40a3_mp / remington700_mp.

#define WEAPONDEF_ADSBOBFACTOR   0x448u
#define WEAPONDEF_ADSVIEWBOBMULT 0x44Cu
#define WEAPONDEF_ADSIDLEAMOUNT   0x48Cu
#define WEAPONDEF_ADSIDLESPEED    0x494u
#define WEAPONDEF_ADSSWAYPITCH    0x4D0u
#define WEAPONDEF_ADSSWAYYAW      0x4D4u
#define WEAPONDEF_ADSSWAYHORIZ    0x4D8u
#define WEAPONDEF_ADSSWAYVERT     0x4DCu

static float s_savedAdsBobFactor[MAX_TRACKED_WEAPONS];
static float s_savedAdsViewBobMult[MAX_TRACKED_WEAPONS];
static float s_savedAdsIdleAmount[MAX_TRACKED_WEAPONS];
static float s_savedAdsIdleSpeed[MAX_TRACKED_WEAPONS];
static float s_savedAdsSwayPitch[MAX_TRACKED_WEAPONS];
static float s_savedAdsSwayYaw[MAX_TRACKED_WEAPONS];
static float s_savedAdsSwayHoriz[MAX_TRACKED_WEAPONS];
static float s_savedAdsSwayVert[MAX_TRACKED_WEAPONS];

static bool  s_savedAdsBobValid[MAX_TRACKED_WEAPONS];
static bool  s_steadyAdsApplied = false;


static void ApplySteadyAdsState()
{
    const bool wantBob  = (cg_steady_ads != nullptr) && cg_steady_ads->current.enabled;
    const bool wantSway = (cg_steady_ads_sway != nullptr) && cg_steady_ads_sway->current.enabled;
    const bool want = wantBob || wantSway;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            volatile float *bobFactor   = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSBOBFACTOR);
            volatile float *viewBobMult = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSVIEWBOBMULT);
            volatile float *idleAmount  = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSIDLEAMOUNT);
            volatile float *idleSpeed   = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSIDLESPEED);
            volatile float *swayPitch   = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYPITCH);
            volatile float *swayYaw     = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYYAW);
            volatile float *swayHoriz   = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYHORIZ);
            volatile float *swayVert    = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYVERT);

            if (!s_savedAdsBobValid[i])
            {
                s_savedAdsBobFactor[i]   = *bobFactor;
                s_savedAdsViewBobMult[i] = *viewBobMult;
                s_savedAdsIdleAmount[i]  = *idleAmount;
                s_savedAdsIdleSpeed[i]   = *idleSpeed;
                s_savedAdsSwayPitch[i]   = *swayPitch;
                s_savedAdsSwayYaw[i]     = *swayYaw;
                s_savedAdsSwayHoriz[i]   = *swayHoriz;
                s_savedAdsSwayVert[i]    = *swayVert;
                s_savedAdsBobValid[i]    = true;
            }

            *bobFactor   = wantBob  ? 0.0f : s_savedAdsBobFactor[i];
            *viewBobMult = wantBob  ? 0.0f : s_savedAdsViewBobMult[i];
            *idleAmount  = wantBob  ? 0.0f : s_savedAdsIdleAmount[i];
            *idleSpeed   = wantBob  ? 0.0f : s_savedAdsIdleSpeed[i];
            *swayPitch   = wantSway ? 0.0f : s_savedAdsSwayPitch[i];
            *swayYaw     = wantSway ? 0.0f : s_savedAdsSwayYaw[i];
            *swayHoriz   = wantSway ? 0.0f : s_savedAdsSwayHoriz[i];
            *swayVert    = wantSway ? 0.0f : s_savedAdsSwayVert[i];
        }
        s_steadyAdsApplied = true;
    }
    else if (s_steadyAdsApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedAdsBobValid[i])
                continue;

            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSBOBFACTOR)   = s_savedAdsBobFactor[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSVIEWBOBMULT) = s_savedAdsViewBobMult[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSIDLEAMOUNT)  = s_savedAdsIdleAmount[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSIDLESPEED)   = s_savedAdsIdleSpeed[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYPITCH)   = s_savedAdsSwayPitch[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYYAW)     = s_savedAdsSwayYaw[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYHORIZ)   = s_savedAdsSwayHoriz[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSSWAYVERT)    = s_savedAdsSwayVert[i];
            }
            s_savedAdsBobValid[i] = false;
        }
        s_steadyAdsApplied = false;
    }
}

// --- Drop scope on rechamber (ProMod bolt-sniper behaviour) -----------------
//
// Vanilla CoD4: holding ADS keeps a bolt sniper scoped through the bolt cycle.
// ProMod sets the weapon-file bool rechamberWhileAds = 0 on the bolt snipers,
// dropping the scope after each shot. That bool lives at weaponDef+0x4F0.
//
// Offsets pinned by calibrating the iw3xo WeaponDef struct against this binary:
// fAdsBobFactor/fAdsViewBobMult/fAdsIdleAmount/adsIdleSpeed compute to
// 0x448/0x44C/0x48C/0x494 -- EXACTLY the binary-confirmed 360 offsets (delta 0),
// so the struct maps 1:1 here. That places, consecutively:
//     boltAction        = 0x4E8   (int)
//     aimDownSight       = 0x4EC   (int)  <- confirmed: 823310E0 does
//                                            "if (weaponDef+0x4ec == 0) force no-ADS"
//     rechamberWhileAds  = 0x4F0   (int)
// (The earlier 0x530 theory was wrong: 0x530 = boltAction was a mis-id; 0x398 =
//  iReloadStartTime, not rechamberTime -- that is why the old 0x398 gate caught
//  the dragunov/shotguns.)
//
// 823310E0 (ADS-fraction advancer) reads 0x4F0 in its
// "if (rechamberWhileAds==0 && weaponState==6) force ps+0xf8 off" branch -> the
// scope drop. Gate on the real boltAction (0x4E8) so only the bolt rechamber
// weapons (m40a3, remington700, winchester1200 + acog variants) are touched;
// the dragunov / m1014 (boltAction==0) are left alone. Write 0 (vanilla reads 1).
//
// 0x530 is still read by 823310E0 as a branch selector; its identity past the
// calibrated region is unconfirmed, so the diag prints its live (vanilla) value
// for the gated weapons -- if writing 0x4F0=0 does not drop the scope, s530
// tells us which advancer branch the m40a3 actually takes.

#define WEAPONDEF_NAME            0x0u    // const char *szInternalName
#define WEAPONDEF_BOLTACTION      0x4E8u  // int boltAction (gate)
#define WEAPONDEF_AIMDOWNSIGHT    0x4ECu  // int aimDownSight (diag; 0x4ec==0 -> no ADS, confirmed)
#define WEAPONDEF_RECHAMBER_ADS   0x4F0u  // int rechamberWhileAds (write 0 = ProMod scope drop)
#define WEAPONDEF_ADS_BRANCH_SEL  0x530u  // 823310E0 branch selector (diag only, identity TBD)

static unsigned int s_savedRWA[MAX_TRACKED_WEAPONS];
static bool         s_savedRWAValid[MAX_TRACKED_WEAPONS];
static bool         s_dropScopeApplied = false;

static void ApplyDropScopeState()
{
    const bool want = (cg_drop_scope != nullptr) && cg_drop_scope->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            // Gate on the real boltAction (0x4E8) != 0.
            if (*reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_BOLTACTION) == 0)
                continue;

            volatile unsigned int *rwa = reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RECHAMBER_ADS);

            if (!s_savedRWAValid[i])
            {
                s_savedRWA[i]      = *rwa;
                s_savedRWAValid[i] = true;
            }

            *rwa = 0u; // rechamberWhileAds = 0 -> ProMod scope-drop on rechamber
        }
        s_dropScopeApplied = true;
    }
    else if (s_dropScopeApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedRWAValid[i])
                continue;

            const unsigned int wd = defs[i];
            if (wd != 0)
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RECHAMBER_ADS) = s_savedRWA[i];

            s_savedRWAValid[i] = false;
        }
        s_dropScopeApplied = false;
    }
}

// Diagnostic: list every boltAction weapon with its runtime szInternalName and
// the live values of boltAction (b), aimDownSight (a), rechamberWhileAds (r) and
// the 0x530 branch selector (s530). With cg_drop_scope on, r reads 0 (our write
// landed); with it off, r reads the vanilla 1. s530 is never written, so it
// always shows the vanilla branch selector.
static void DrawDropScopeDiag()
{
    if (cg_drop_scope_diag == nullptr || !cg_drop_scope_diag->current.enabled)
        return;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    static Font_s *f = R_RegisterFont("fonts/consoleFont");
    static const float col[4] = {0.4f, 1.0f, 0.6f, 1.0f};
    float y = 210.0f;
    int shown = 0;
    for (unsigned int i = 1; i <= count && shown < 12; ++i)
    {
        const unsigned int wd = defs[i];
        if (wd == 0)
            continue;
        const unsigned int b = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_BOLTACTION);
        if (b == 0)
            continue;
        const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
        const unsigned int a  = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_AIMDOWNSIGHT);
        const unsigned int r  = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RECHAMBER_ADS);
        const unsigned int s5 = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_ADS_BRANCH_SEL);
        char line[160];
        sprintf_s(line, sizeof(line), "DS i=%u '%s' b=%u a=%u r=%u s530=%u", i,
                  (name != nullptr) ? name : "(null)", b, a, r, s5);
        R_AddCmdDrawText(line, 160, f, 10.0f, y, 1.0f, 1.0f, 0.0f, col, 0);
        y += 14.0f;
        ++shown;
    }
    if (shown == 0)
    {
        char line[64];
        sprintf_s(line, sizeof(line), "DS: no boltAction weapons (cnt=%u)", count);
        R_AddCmdDrawText(line, 64, f, 10.0f, 210.0f, 1.0f, 1.0f, 0.0f, col, 0);
    }
}

// --- ProMod native weaponDef writer (Objective 2) ---------------------------
//
// Per-frame data-write of ProMod weapon-file values into the shared
// bg_weaponDefs array, same proven technique as the steady-ADS / scope-drop
// writers above (the server reads this array authoritatively on the listen
// host). Offsets from the validated map; values from the ProMod-vs-stock diff.
// loc[] is the +0x10 "late region" -- the riskiest offsets, so the diag reads
// them back. NOTE: while Tangie's GSC damage mimic is still live (Objective 3
// not yet done), it MASKS these in actual gameplay -- the diag is the Obj-2
// proof that the write lands; deleting the mimic makes it drive damage.

#define WEAPONDEF_DAMAGE        0x34Cu  // int   iDamage           (region A)
#define WEAPONDEF_PLAYERDAMAGE  0x350u  // int   playerDamage      (region A)
#define WEAPONDEF_MINDAMAGE     0x800u  // int   minDamage         (region B, +0x10)
#define WEAPONDEF_MAXDMGRANGE   0x808u  // float fMaxDamageRange   (region B)
#define WEAPONDEF_MINDMGRANGE   0x80Cu  // float fMinDamageRange   (region B)
#define WEAPONDEF_LOC_BASE      0x81Cu  // float loc[19]; helmet=1 head=2 neck=3 torsoU=4 torsoL=5

// --- Pass #2 weapon-feel offsets ---------------------------------------------
// fireTime/rechamber are adjacent to the confirmed damage anchor 0x34C, all in
// region A (delta 0). adsTransIn/Out were derived from the iw3xo WeaponDef struct
// and anchor-validated: a full struct recompute reproduced every doc anchor
// (damage 0x34C, fireTime 0x36C, hipStandMin 0x450, adsViewKickPitchMin 0x700,
// loc 0x81C), so region A is delta 0 and these land at 0x484/0x488. All five are
// int milliseconds in the runtime weaponDef (i-prefixed in the struct); the diag
// reads them back so a wrong offset/type shows as garbage, not a silent miss.
#define WEAPONDEF_FIRETIME       0x36Cu // int ms (region A; adjacent to damage 0x34C)
#define WEAPONDEF_RECHAMBERTIME  0x370u // int ms (region A)
#define WEAPONDEF_RECHAMBERBOLT  0x374u // int ms (region A)
#define WEAPONDEF_ADSTRANSIN     0x484u // int ms (region A; derived + anchor-validated)
#define WEAPONDEF_ADSTRANSOUT    0x488u // int ms (region A; derived + anchor-validated)
#define WEAPONDEF_HIPSTANDMIN    0x450u // float (region A; confirmed anchor)
#define WEAPONDEF_HIPDUCKEDMIN   0x454u // float
#define WEAPONDEF_HIPPRONEMIN    0x458u // float
#define WEAPONDEF_HIPSTANDMAX    0x45Cu // float
#define WEAPONDEF_HIPDUCKEDMAX   0x460u // float
#define WEAPONDEF_HIPPRONEMAX    0x464u // float
#define WEAPONDEF_HIPDECAYRATE   0x468u // float
#define WEAPONDEF_HIPFIREADD     0x46Cu // float (0x470 TurnAdd / 0x474 MoveAdd skipped: ProMod leaves them)
#define WEAPONDEF_HIPDUCKEDDECAY 0x478u // float
#define WEAPONDEF_HIPPRONEDECAY  0x47Cu // float
// Pass #3 weapon-stat parity (all region A, anchor-validated; int ms unless noted)
#define WEAPONDEF_MELEECHARGE    0x364u // int ms  (g3_silencer 1.3->0.16)
#define WEAPONDEF_DROPTIME       0x3A4u // int ms  (m16 0.25->0.5)
#define WEAPONDEF_QUICKDROP      0x3B4u // int ms  (m16 0.15->0.3)
#define WEAPONDEF_EMPTYDROP      0x3C4u // int ms  (m16 0.25->0.5)
#define WEAPONDEF_HIPIDLE        0x490u // float   (g36c 70->30; distinct from ADS idle 0x48C/0x494)
#define WEAPONDEF_ENEMYXHAIR     0x410u // float enemyCrosshairRange (ProMod 0 = no red enemy crosshair)
#define WEAPONDEF_XHAIRCOLOR     0x414u // int   crosshairColorChange (ProMod 0)

struct ProModWeap
{
    const char *name;
    int   damage;       // -1   = leave field unchanged
    int   minDamage;    // -1   = leave
    int   playerDamage; // -1   = leave
    float maxRange;     // <0   = leave
    float minRange;     // <0   = leave
    float locHelmet, locHead, locNeck, locTorsoU, locTorsoL; // <0 = leave
    // --- Pass #2: weapon feel. int ms (-1 = leave); hipSpread float (<0 = leave) ---
    int   fireTime;
    int   rechamberTime;
    int   rechamberBoltTime;
    int   adsTransInTime;
    int   adsTransOutTime;
    float hipStandMin, hipDuckedMin, hipProneMin;
    float hipStandMax, hipDuckedMax, hipProneMax;
    float hipDecayRate, hipFireAdd;
    float hipDuckedDecay, hipProneDecay;
    // --- Pass #3: handling. int ms (-1 = leave); hipIdleAmount float (<0 = leave) ---
    int   meleeChargeDelay;
    int   dropTime, quickDropTime, emptyDropTime;
    float hipIdleAmount;
};

// Pass #1: snipers (body OHK zones 4.5; damage unchanged from stock) + the two
// sharp-falloff SMGs. Pass #2 adds weapon feel: sniper rechamber/adsTrans/hipSpread
// and the deagle fireTime cap (the A/B canary). fireTime is per-weapon, not a
// blanket 0.1 -- only pistols change; snipers/SMGs keep their stock rate (fire -1).
// hipSpread differs per sniper: m40a3 leaves DecayRate/FireAdd/Decays stock (-1),
// r700 tightens them. rechamberWhileAds (0x4F0) stays on the cg_drop_scope toggle,
// NOT written here, so the two writers never fight over that field.
// Field order: name | dmg min plD maxR minR | locHe locHd locNk locTU locTL |
//   fire rcm bolt adsI adsO | hSMin hDMin hPMin hSMax hDMax hPMax | hDecay hFire hDDec hPDec
static const ProModWeap kProModWeaps[] = {
    {"m40a3_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    4.5f,  4.5f,  4.5f,  4.5f,  4.5f,  -1,   1000, 650,  -1,   -1,   3.8f,  3.4f,  3.0f,  8.0f,  7.0f,  6.5f,  -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"remington700_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    4.5f,  4.5f,  4.5f,  4.5f,  4.5f,  -1,   1000, 650,  -1,   -1,   3.8f,  3.4f,  3.0f,  8.0f,  7.0f,  6.5f,  4.0f,   0.6f,  1.05f,  1.1f,   -1,   -1,   -1,   -1,   -1.0f,},
    {"ak74u_mp", 50,  5,   50,   1.0f,   1500.0f,  -1.0f, -1.0f, 1.4f,  1.4f,  1.2f,  78,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"ak74u_silencer_mp", -1,  5,   50,   1.0f,   -1.0f,    -1.0f, -1.0f, 1.4f,  1.4f,  1.2f,  -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"mp5_mp", 50,  5,   -1,   1.0f,   1500.0f,  -1.0f, -1.0f, 1.4f,  1.4f,  1.2f,  -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"mp5_silencer_mp", -1,  5,   -1,   1.0f,   1500.0f,  -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"deserteagle_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"deserteaglegold_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"beretta_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"beretta_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"colt45_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"colt45_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"usp_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"usp_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"g3_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"g3_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  160,  -1,   -1,   -1,   -1.0f,},
    {"m14_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"m14_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 100,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
    {"g36c_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   30.0f,},
    {"m16_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   500,  300,  500,  -1.0f,},
    {"m16_silencer_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1,   -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   500,  300,  500,  -1.0f,},
    {"winchester1200_mp", -1,  -1,  -1,   -1.0f,  -1.0f,    -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, 383,  -1,   -1,   -1,   -1,   -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f, -1.0f,  -1.0f, -1.0f,  -1.0f,  -1,   -1,   -1,   -1,   -1.0f,},
};

static const ProModWeap *FindProModWeap(const char *name)
{
    if (name == nullptr)
        return nullptr;
    for (unsigned int k = 0; k < sizeof(kProModWeaps) / sizeof(kProModWeaps[0]); ++k)
        if (strcmp(kProModWeaps[k].name, name) == 0)
            return &kProModWeaps[k];
    return nullptr;
}

struct SavedProModWeap
{
    int   damage, minDamage, playerDamage;
    float maxRange, minRange;
    float locHelmet, locHead, locNeck, locTorsoU, locTorsoL;
    int   fireTime, rechamberTime, rechamberBoltTime, adsTransInTime, adsTransOutTime;
    float hipStandMin, hipDuckedMin, hipProneMin, hipStandMax, hipDuckedMax, hipProneMax;
    float hipDecayRate, hipFireAdd, hipDuckedDecay, hipProneDecay;
    int   meleeChargeDelay, dropTime, quickDropTime, emptyDropTime;
    float hipIdleAmount;
};
static SavedProModWeap s_savedPMW[MAX_TRACKED_WEAPONS];
static bool s_savedPMWValid[MAX_TRACKED_WEAPONS];
static bool s_promodWeaponsApplied = false;

static void ApplyProModWeaponsState()
{
    const bool want = (cg_promod_weapons != nullptr) && cg_promod_weapons->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
            const ProModWeap *e = FindProModWeap(name);
            if (e == nullptr)
                continue;

            if (!s_savedPMWValid[i])
            {
                SavedProModWeap &s = s_savedPMW[i];
                s.damage       = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DAMAGE);
                s.minDamage    = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MINDAMAGE);
                s.playerDamage = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_PLAYERDAMAGE);
                s.maxRange     = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MAXDMGRANGE);
                s.minRange     = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MINDMGRANGE);
                s.locHelmet    = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 1 * 4);
                s.locHead      = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 2 * 4);
                s.locNeck      = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 3 * 4);
                s.locTorsoU    = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 4 * 4);
                s.locTorsoL    = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 5 * 4);
                s.fireTime          = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_FIRETIME);
                s.rechamberTime     = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERTIME);
                s.rechamberBoltTime = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERBOLT);
                s.adsTransInTime    = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSIN);
                s.adsTransOutTime   = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSOUT);
                s.hipStandMin       = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMIN);
                s.hipDuckedMin      = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMIN);
                s.hipProneMin       = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMIN);
                s.hipStandMax       = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMAX);
                s.hipDuckedMax      = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMAX);
                s.hipProneMax       = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMAX);
                s.hipDecayRate      = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDECAYRATE);
                s.hipFireAdd        = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPFIREADD);
                s.hipDuckedDecay    = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDDECAY);
                s.hipProneDecay     = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEDECAY);
                s.meleeChargeDelay  = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MELEECHARGE);
                s.dropTime          = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DROPTIME);
                s.quickDropTime     = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_QUICKDROP);
                s.emptyDropTime     = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_EMPTYDROP);
                s.hipIdleAmount     = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPIDLE);
                s_savedPMWValid[i] = true;
            }

            if (e->damage       >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DAMAGE)         = e->damage;
            if (e->minDamage    >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MINDAMAGE)      = e->minDamage;
            if (e->playerDamage >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_PLAYERDAMAGE)   = e->playerDamage;
            if (e->maxRange     >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MAXDMGRANGE)    = e->maxRange;
            if (e->minRange     >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MINDMGRANGE)    = e->minRange;
            if (e->locHelmet    >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 1*4) = e->locHelmet;
            if (e->locHead      >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 2*4) = e->locHead;
            if (e->locNeck      >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 3*4) = e->locNeck;
            if (e->locTorsoU    >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 4*4) = e->locTorsoU;
            if (e->locTorsoL    >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 5*4) = e->locTorsoL;
            if (e->fireTime          >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_FIRETIME)       = e->fireTime;
            if (e->rechamberTime     >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERTIME)  = e->rechamberTime;
            if (e->rechamberBoltTime >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERBOLT)  = e->rechamberBoltTime;
            if (e->adsTransInTime    >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSIN)     = e->adsTransInTime;
            if (e->adsTransOutTime   >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSOUT)    = e->adsTransOutTime;
            if (e->hipStandMin       >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMIN)    = e->hipStandMin;
            if (e->hipDuckedMin      >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMIN)   = e->hipDuckedMin;
            if (e->hipProneMin       >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMIN)    = e->hipProneMin;
            if (e->hipStandMax       >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMAX)    = e->hipStandMax;
            if (e->hipDuckedMax      >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMAX)   = e->hipDuckedMax;
            if (e->hipProneMax       >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMAX)    = e->hipProneMax;
            if (e->hipDecayRate      >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDECAYRATE)   = e->hipDecayRate;
            if (e->hipFireAdd        >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPFIREADD)     = e->hipFireAdd;
            if (e->hipDuckedDecay    >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDDECAY) = e->hipDuckedDecay;
            if (e->hipProneDecay     >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEDECAY)  = e->hipProneDecay;
            if (e->meleeChargeDelay  >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MELEECHARGE)    = e->meleeChargeDelay;
            if (e->dropTime          >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DROPTIME)       = e->dropTime;
            if (e->quickDropTime     >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_QUICKDROP)      = e->quickDropTime;
            if (e->emptyDropTime     >= 0)    *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_EMPTYDROP)      = e->emptyDropTime;
            if (e->hipIdleAmount     >= 0.0f) *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPIDLE)        = e->hipIdleAmount;
        }
        s_promodWeaponsApplied = true;
    }
    else if (s_promodWeaponsApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedPMWValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                const SavedProModWeap &s = s_savedPMW[i];
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DAMAGE)         = s.damage;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MINDAMAGE)      = s.minDamage;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_PLAYERDAMAGE)   = s.playerDamage;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MAXDMGRANGE)    = s.maxRange;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MINDMGRANGE)    = s.minRange;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 1*4) = s.locHelmet;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 2*4) = s.locHead;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 3*4) = s.locNeck;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 4*4) = s.locTorsoU;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 5*4) = s.locTorsoL;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_FIRETIME)       = s.fireTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERTIME)  = s.rechamberTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERBOLT)  = s.rechamberBoltTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSIN)     = s.adsTransInTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSOUT)    = s.adsTransOutTime;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMIN)    = s.hipStandMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMIN)   = s.hipDuckedMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMIN)    = s.hipProneMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMAX)    = s.hipStandMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMAX)   = s.hipDuckedMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMAX)    = s.hipProneMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDECAYRATE)   = s.hipDecayRate;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPFIREADD)     = s.hipFireAdd;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDDECAY) = s.hipDuckedDecay;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEDECAY)  = s.hipProneDecay;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MELEECHARGE)    = s.meleeChargeDelay;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DROPTIME)       = s.dropTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_QUICKDROP)      = s.quickDropTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_EMPTYDROP)      = s.emptyDropTime;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPIDLE)        = s.hipIdleAmount;
            }
            s_savedPMWValid[i] = false;
        }
        s_promodWeaponsApplied = false;
    }
}

// --- Sniper ADS transition-speed fix (build v111) ---------------------------
// Function_823310E0 advances the ADS fraction by dt_ms * weaponDef[0x7F8] when
// zooming IN and dt_ms * weaponDef[0x7FC] when zooming OUT -- precomputed RATES
// (1/transTime_ms), floats. The design-time adsTransInTime/OutTime at 0x484/0x488
// are NOT read at runtime, which is why writing them never changed scope speed.
// ProMod tightens the two bolt snipers: transIn 0.4->0.25s (rate x1.6), transOut
// 0.6->0.4s (rate x1.5). Save the stock rate once, write stock*ratio each frame
// (idempotent -- no compounding), restore on disable. Rides cg_promod_weapons.
//
// v112 FIX: the v111 save-and-multiply below compounded. 0x7F8/0x7FC live in
// common_mp.ff (session-persistent, never rebuilt between maps) while the static
// save flag clears on transitions, so a re-capture read the already-multiplied
// rate back as "stock" and multiplied again (log proof: m40a3 captured 0.0025
// fresh, then 0.004 = 0.0025 * 1.6). Replaced with an ABSOLUTE write of fixed
// targets every frame -- never reads the current rate, so it cannot compound on
// any map/gametype/restart sequence. Stock (fresh [ADSFIX] capture): in 0.0025
// (1/400ms, transIn 0.4s), out 0.0016667 (1/600ms, transOut 0.6s). ProMod:
// transIn 0.25s -> 0.004, transOut 0.4s -> 0.0025 (== stock*1.6 / stock*1.5).
#define WEAPONDEF_ADSINRATE  0x7F8u // float: ADS zoom-in rate  (frac per ms)
#define WEAPONDEF_ADSOUTRATE 0x7FCu // float: ADS zoom-out rate (frac per ms)

static const float kProModAdsInRate  = 0.004f;         // 1/250ms  (transIn 0.25s)
static const float kProModAdsOutRate = 0.0025f;        // 1/400ms  (transOut 0.4s)
static const float kStockAdsInRate   = 0.0025f;        // 1/400ms  (transIn 0.4s)
static const float kStockAdsOutRate  = 0.00166666667f; // 1/600ms  (transOut 0.6s)

static bool s_sniperAdsApplied = false;

static bool IsSniperAdsWeap(const char *name)
{
    return name != nullptr &&
           (strcmp(name, "m40a3_mp") == 0 || strcmp(name, "remington700_mp") == 0);
}

static void ApplySniperAdsState()
{
    const bool want = (cg_promod_weapons != nullptr) && cg_promod_weapons->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;

    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;
            const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
            if (!IsSniperAdsWeap(name))
                continue;

            // Absolute write -- never reads the current rate, so it cannot compound.
            *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSINRATE)  = kProModAdsInRate;
            *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSOUTRATE) = kProModAdsOutRate;
        }
        s_sniperAdsApplied = true;
    }
    else if (s_sniperAdsApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;
            const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
            if (!IsSniperAdsWeap(name))
                continue;
            *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSINRATE)  = kStockAdsInRate;
            *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSOUTRATE) = kStockAdsOutRate;
        }
        s_sniperAdsApplied = false;
    }
}

// --- v96: hide the primary viewmodel (gun) for a GSC-driven window -----------
// The camo double-raise on respawn has no safe single-point suppressor in the
// gun anim pipeline. Instead borrow the engine own "no primary viewmodel" state:
// the viewmodel draw loop (Function_82318190) selects the gun by matching the
// active index at cg+0x44CE4, and uses 0x3FF as the sentinel for "no primary".
// Forcing 0x3FF here -- in OnCG_DrawActive, AFTER prediction set the real index,
// BEFORE the render loop reads it -- drops the gun from the draw this frame only.
// Gameplay/prediction are untouched (they ran earlier with the real value); the
// weapon anim advances underneath, so when GSC clears the window the gun reveals
// already raised. GSC opens the window on respawn (cg_vm_hide 1 -> wait -> 0).
static void HideViewModelState()
{
    if (cg_vm_hide == nullptr || !cg_vm_hide->current.enabled)
        return;
    const int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    if (cgBase == 0)
        return;
    *reinterpret_cast<volatile uint32_t *>(cgBase + 0x44CE4u) = 0x3FFu; // engine "no primary viewmodel" sentinel
}

// --- ProMod: no red enemy crosshair (rides cg_promod_weapons) ----------------
// ProMod zeroes enemyCrosshairRange + crosshairColorChange on every weapon so
// the crosshair never reddens over an enemy (a comp anti-info change). Global
// per-weapon data-null, same save/restore shape as the muzzle-flash nuller, and
// gated on cg_promod_weapons so it comes on with the rest of the weapon port.
static float s_savedEnemyXhair[MAX_TRACKED_WEAPONS];
static int   s_savedXhairColor[MAX_TRACKED_WEAPONS];
static bool  s_savedXhairValid[MAX_TRACKED_WEAPONS];
static bool  s_xhairApplied = false;

static void ApplyNoEnemyCrosshairState()
{
    const bool want = (cg_promod_weapons != nullptr) && cg_promod_weapons->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;
            volatile float *range = reinterpret_cast<volatile float *>(wd + WEAPONDEF_ENEMYXHAIR);
            volatile int   *chg   = reinterpret_cast<volatile int   *>(wd + WEAPONDEF_XHAIRCOLOR);
            if (!s_savedXhairValid[i])
            {
                s_savedEnemyXhair[i] = *range;
                s_savedXhairColor[i] = *chg;
                s_savedXhairValid[i] = true;
            }
            *range = 0.0f;
            *chg   = 0;
        }
        s_xhairApplied = true;
    }
    else if (s_xhairApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedXhairValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ENEMYXHAIR) = s_savedEnemyXhair[i];
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_XHAIRCOLOR) = s_savedXhairColor[i];
            }
            s_savedXhairValid[i] = false;
        }
        s_xhairApplied = false;
    }
}

// --- Crosshair (reticle) size writer + scanner ------------------------------
// reticleCenterSize / reticleSideSize / reticleMinOfs are 3 consecutive ints
// sitting right after the reticleCenter+reticleSide material POINTERS, in the
// weaponDef _pad0 region just below damage (0x34C). ProMod never touches them;
// this is a pure cosmetic resize. Offset is a dvar (default 0x244) until the
// scanner confirms it -- writes are guarded so a wrong offset is a no-op.
#define RETICLE_PLAUSIBLE_MAX 2048
static int  s_savedReticleC[MAX_TRACKED_WEAPONS];
static int  s_savedReticleS[MAX_TRACKED_WEAPONS];
static int  s_savedReticleOff[MAX_TRACKED_WEAPONS];
static bool s_savedReticleValid[MAX_TRACKED_WEAPONS];
static bool s_reticleApplied = false;

static void ApplyReticleState()
{
    const int side = (cg_reticle_size   != nullptr) ? cg_reticle_size->current.integer   : 0;
    const int cen  = (cg_reticle_center != nullptr) ? cg_reticle_center->current.integer : -1;
    const int off  = (cg_reticle_off    != nullptr) ? cg_reticle_off->current.integer    : 0x244;
    const bool want = (side > 0) || (cen >= 0);

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1) count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0) continue;
            if (s_savedReticleValid[i] && s_savedReticleOff[i] != off) // offset retuned
            {
                *reinterpret_cast<volatile int *>(wd + s_savedReticleOff[i])     = s_savedReticleC[i];
                *reinterpret_cast<volatile int *>(wd + s_savedReticleOff[i] + 4) = s_savedReticleS[i];
                s_savedReticleValid[i] = false;
            }
            volatile int *c = reinterpret_cast<volatile int *>(wd + off);
            volatile int *s = reinterpret_cast<volatile int *>(wd + off + 4);
            const int cc = *c, cs = *s;
            if (cc < 0 || cc > RETICLE_PLAUSIBLE_MAX || cs < 0 || cs > RETICLE_PLAUSIBLE_MAX)
                continue; // not reticle ints -> skip, no crash
            if (!s_savedReticleValid[i])
            {
                s_savedReticleC[i] = cc; s_savedReticleS[i] = cs;
                s_savedReticleOff[i] = off; s_savedReticleValid[i] = true;
            }
            if (cen  >= 0) *c = cen;
            if (side >  0) *s = side;
        }
        s_reticleApplied = true;
    }
    else if (s_reticleApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedReticleValid[i]) continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile int *>(wd + s_savedReticleOff[i])     = s_savedReticleC[i];
                *reinterpret_cast<volatile int *>(wd + s_savedReticleOff[i] + 4) = s_savedReticleS[i];
            }
            s_savedReticleValid[i] = false;
        }
        s_reticleApplied = false;
    }
}

// Dumps the 0x230..0x25C window for mp5_mp. Signature: two BIG NEGATIVE values
// (reticleCenter + reticleSide material pointers) then THREE small positives =
// centerSize, sideSize, minOfs. First small positive after the pointer pair is
// reticleCenterSize -> set cg_reticle_off to it.
static void DrawReticleDiag()
{
    if (cg_reticle_diag == nullptr || !cg_reticle_diag->current.enabled) return;
    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1) count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
    unsigned int wd = 0;
    for (unsigned int i = 1; i <= count; ++i)
    {
        const unsigned int d = defs[i];
        if (d == 0) continue;
        const char *nm = *reinterpret_cast<const char *const volatile *>(d + WEAPONDEF_NAME);
        if (nm != nullptr && strcmp(nm, "mp5_mp") == 0) { wd = d; break; }
    }
    if (wd == 0)
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int d = defs[i];
            if (d == 0) continue;
            const char *nm = *reinterpret_cast<const char *const volatile *>(d + WEAPONDEF_NAME);
            if (nm != nullptr && FindProModWeap(nm) != nullptr) { wd = d; break; }
        }
    if (wd == 0) return;
    static Font_s *f = R_RegisterFont("fonts/consoleFont");
    static const float col[4] = {0.5f, 0.9f, 1.0f, 1.0f};
    float y = 220.0f;
    const char *nm = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
    char hdr[96];
    sprintf_s(hdr, sizeof(hdr), "RETSCAN '%s' (2 big-neg ptrs, then 3 small ints)", nm ? nm : "?");
    R_AddCmdDrawText(hdr, 96, f, 10.0f, y, 1.0f, 1.0f, 0.0f, col, 0); y += 14.0f;
    for (unsigned int off = 0x230; off <= 0x25C; off += 4)
    {
        const int v = *reinterpret_cast<volatile int *>(wd + off);
        char line[96];
        sprintf_s(line, sizeof(line), "  0x%X = %d", off, v);
        R_AddCmdDrawText(line, 96, f, 10.0f, y, 1.0f, 1.0f, 0.0f, col, 0); y += 14.0f;
    }
}

// Diagnostic / offset validator. Reads the LIVE fields for the tracked weapons
// regardless of the writer state: writer OFF -> stock values (sanity-check the
// offsets aren't garbage), writer ON -> ProMod values (the write landed).
static void DrawProModWeaponsDiag()
{
    if (cg_promod_weapons_diag == nullptr || !cg_promod_weapons_diag->current.enabled)
        return;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    static Font_s *f = R_RegisterFont("fonts/consoleFont");
    static const float col[4] = {1.0f, 0.85f, 0.4f, 1.0f};
    float y = 300.0f;
    int shown = 0;
    for (unsigned int i = 1; i <= count && shown < 22; ++i)
    {
        const unsigned int wd = defs[i];
        if (wd == 0)
            continue;
        const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
        const ProModWeap *e = FindProModWeap(name);
        if (e == nullptr)
            continue;

        const int   dmg  = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DAMAGE);
        const int   mind = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MINDAMAGE);
        const float maxr = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MAXDMGRANGE);
        const float minr = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MINDMGRANGE);
        const float lHd  = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 2 * 4);
        const float lTU  = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 4 * 4);
        const int   fire = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_FIRETIME);
        char line[200];
        sprintf_s(line, sizeof(line), "PW '%s' dmg=%d min=%d maxR=%.0f minR=%.0f lHead=%.2f lTorsoU=%.2f fire=%.3f",
                  (name != nullptr) ? name : "(null)", dmg, mind, maxr, minr, lHd, lTU, fire / 1000.0);
        R_AddCmdDrawText(line, 200, f, 10.0f, y, 1.0f, 1.0f, 0.0f, col, 0);
        y += 14.0f;
        ++shown;

        // Pass #2: snipers get a second line proving the NEW offsets A/B, the
        // same way the loc block was proven in Pass #1. writer OFF = stock
        // (m40a3: rcm=866 bolt=350 adsI=400 adsO=600 hSM=10.00 hFA=1.00);
        // writer ON = ProMod (rcm=1000 bolt=650 adsI=250 adsO=400 hSM=3.80,
        // hFA stays 1.00 on m40a3, 0.60 on r700). A garbage/huge/negative
        // readback flags a wrong offset or an int/float type mismatch.
        if (e->rechamberTime >= 0)
        {
            const int   rcm  = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERTIME);
            const int   bolt = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERBOLT);
            const int   adsI = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSIN);
            const int   adsO = *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSOUT);
            const float hSM  = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMIN);
            const float hFA  = *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPFIREADD);
            char line2[200];
            sprintf_s(line2, sizeof(line2), "   rcm=%d bolt=%d adsI=%d adsO=%d hSM=%.2f hFA=%.2f",
                      rcm, bolt, adsI, adsO, hSM, hFA);
            R_AddCmdDrawText(line2, 200, f, 10.0f, y, 1.0f, 1.0f, 0.0f, col, 0);
            y += 14.0f;
        }
    }
}

// --- ProMod grenade explosion writer + region scanner (Objective 4) ---------
//
// Explosion damage is the confirmed part: ProMod drops frag inner 300->270 and
// outer 75->67.5 on both frag variants. Offsets 0x55C/0x560 are region A,
// delta 0 vs the validated map (same basis as the weapon writer). The write is
// SELF-TYPING: the field is read first and the value's magnitude says whether
// it is stored int or float (stock 75/300 read as a small int, but the same
// bytes read as a float are ~1e-43 -- unambiguous), so a wrong type guess can
// never land. Save/restore is raw 32-bit, type-agnostic.
//
// cookOffHold (no-cook) and fuseTime (2.5->3.5) are NOT written here yet: their
// offsets are unconfirmed and not pinnable from Ghidra (no symbol, no runtime
// sub-field xref). The scanner below dumps the frag weaponDef region so those
// two offsets can be read off-screen in one shot -- cookOffHold reads as int 1,
// fuseTime as float 2.500 -- anchored by the known explosion ints at 0x55C/
// 0x560. Once read, the clean build hardcodes both writes and drops the scanner.

#define WEAPONDEF_EXPL_INNER 0x55Cu  // explosionInnerDamage (confirmed, region A)
#define WEAPONDEF_EXPL_OUTER 0x560u  // explosionOuterDamage (confirmed, region A)
#define WEAPONDEF_COOKOFFHOLD  0x4FCu  // cookOffHold (confirmed: frag=1 vs smoke=0)
#define WEAPONDEF_FUSETIME     0x3ECu  // fuseTime, int ms (confirmed: frag_short stock 2500)
#define WEAPONDEF_RELOADSOUND  0x1B0u  // reloadSound; reloadSoundPlayer at +0x1B4 (snd_alias_list_t*).
                                       // Confirmed in-game (BUILD v126): stock 0x8263A33C, shared by
                                       // frag/frag_short/flash; smoke = null. Null both = PC ProMod silence.

struct ProModNade
{
    const char *name;
    float inner;    // explosionInnerDamage; <0 = leave
    float outer;    // explosionOuterDamage; <0 = leave
    int   cook;     // cookOffHold (0x4FC); <0 = leave
    int   fuseMs;   // fuseTime int ms (0x3EC); <0 = leave
    bool  killRel;  // true = null reloadSound + reloadSoundPlayer (ProMod silences the
                    // grenade pull/switch sfx; PC ProMod blanks these on frag/short/flash)
};
static const ProModNade kProModNades[] = {
    // ProMod: frag cookOffHold 1->0 (no cook); short fuseTime 2.5->3.5s; both 270/67.5 blast.
    // reloadSound silenced on all three grenades that carry it (flash changes ONLY the sound).
    {"frag_grenade_mp",       270.0f, 67.5f,  0,   -1, true},
    {"frag_grenade_short_mp", 270.0f, 67.5f, -1, 3500, true},
    {"flash_grenade_mp",       -1.0f, -1.0f, -1,   -1, true},
};

static const ProModNade *FindProModNade(const char *name)
{
    if (name == nullptr)
        return nullptr;
    for (unsigned int k = 0; k < sizeof(kProModNades) / sizeof(kProModNades[0]); ++k)
        if (strcmp(kProModNades[k].name, name) == 0)
            return &kProModNades[k];
    return nullptr;
}

// Self-typing field write. Reads the raw 32-bit word: a small positive int
// (stock 75/300) means the field is an int -> write a truncated int (67.5->67,
// matching what the GDT compiler stores anyway); otherwise interpret as a float
// in a sane range and write the exact float. Anything else: leave it.
static void WriteTypedExpl(unsigned int fieldAddr, float val)
{
    volatile int *iw = reinterpret_cast<volatile int *>(fieldAddr);
    const int raw = *iw;
    if (raw > 0 && raw < 100000)
    {
        *iw = static_cast<int>(val);
    }
    else
    {
        volatile float *fw = reinterpret_cast<volatile float *>(fieldAddr);
        const float f = *fw;
        if (f > 1.0f && f < 1.0e9f)
            *fw = val;
    }
}

static unsigned int s_savedExplInner[MAX_TRACKED_WEAPONS];
static unsigned int s_savedExplOuter[MAX_TRACKED_WEAPONS];
static int          s_savedCook[MAX_TRACKED_WEAPONS];
static int          s_savedFuse[MAX_TRACKED_WEAPONS];
static bool s_savedNadeValid[MAX_TRACKED_WEAPONS];
static bool s_promodNadesApplied = false;

// --- reloadSound silencer -----------------------------------------------------
//
// PC ProMod blanks reloadSound + reloadSoundPlayer on frag/frag_short/flash so
// the grenade pull/switch no longer plays weap_fraggrenade_reload. Both are
// snd_alias_list_t* at weaponDef+0x1B0 / +0x1B4 (WEAPONDEF_RELOADSOUND, confirmed
// in-game). Nulling the two pointers == PC's empty-string field. Originals are
// saved alongside the explosion state (same weapons, same frame) for a clean
// restore when the ProMod set is toggled off.
static unsigned int s_savedRelSnd[MAX_TRACKED_WEAPONS];
static unsigned int s_savedRelSndPlayer[MAX_TRACKED_WEAPONS];

static void ApplyProModGrenadesState()
{
    // Rides the weapon writer toggle so it comes on with the rest of ProMod;
    // no new gameplay dvar (GSC raises cg_promod_weapons for the promod set).
    const bool want = (cg_promod_weapons != nullptr) && cg_promod_weapons->current.enabled;

    unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
    if (count > MAX_TRACKED_WEAPONS - 1)
        count = MAX_TRACKED_WEAPONS - 1;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);

    if (want)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;
            const char *name = *reinterpret_cast<const char *const volatile *>(wd + WEAPONDEF_NAME);
            const ProModNade *e = FindProModNade(name);
            if (e == nullptr)
                continue;

            if (!s_savedNadeValid[i])
            {
                s_savedExplInner[i]    = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_INNER);
                s_savedExplOuter[i]    = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_OUTER);
                s_savedCook[i]         = *reinterpret_cast<volatile int *>(wd + WEAPONDEF_COOKOFFHOLD);
                s_savedFuse[i]         = *reinterpret_cast<volatile int *>(wd + WEAPONDEF_FUSETIME);
                s_savedRelSnd[i]       = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND);
                s_savedRelSndPlayer[i] = *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND + 4);
                s_savedNadeValid[i]    = true;
            }
            if (e->inner >= 0.0f) WriteTypedExpl(wd + WEAPONDEF_EXPL_INNER, e->inner);
            if (e->outer >= 0.0f) WriteTypedExpl(wd + WEAPONDEF_EXPL_OUTER, e->outer);
            if (e->cook   >= 0)   *reinterpret_cast<volatile int *>(wd + WEAPONDEF_COOKOFFHOLD) = e->cook;
            if (e->fuseMs >= 0)   *reinterpret_cast<volatile int *>(wd + WEAPONDEF_FUSETIME)    = e->fuseMs;

            // ProMod: silence the grenade pull/switch sound (reloadSound + reloadSoundPlayer).
            if (e->killRel)
            {
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND)     = 0;
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND + 4) = 0;
            }
        }
        s_promodNadesApplied = true;
    }
    else if (s_promodNadesApplied)
    {
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedNadeValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_INNER) = s_savedExplInner[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_OUTER) = s_savedExplOuter[i];
                *reinterpret_cast<volatile int *>(wd + WEAPONDEF_COOKOFFHOLD) = s_savedCook[i];
                *reinterpret_cast<volatile int *>(wd + WEAPONDEF_FUSETIME)    = s_savedFuse[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND)     = s_savedRelSnd[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND + 4) = s_savedRelSndPlayer[i];
            }
            s_savedNadeValid[i] = false;
        }
        s_promodNadesApplied = false;
    }
}

// v23 caster radar publisher. The compass projection basis -- world origin
// (cg+0x4e480/4), world size (cg+0x4e488/c) and north vector (cg+0x4e478/4) --
// is STATIC per map, so we publish it once per map via Cbuf `set` (the string
// path getdvarfloat reads reliably). GSC then projects every player with this
// basis and draws the map + dots as hudelems, which render in plain spectate
// (unlike a DLL draw from the 3D OnCG_DrawActive pass). Pure data reads/writes,
// no detour, no render-pass dependency.
static void PublishCasterBounds()
{
    if (caster_publish == nullptr || !caster_publish->current.enabled)
        return;

    const char *mn = Dvar_GetString("mapname");
    if (mn == nullptr || mn[0] == '\0')
        return;

    static char lastMap[64] = {0};
    static bool published = false;

    bool sameMap = true;
    for (int k = 0; k < 63; ++k)
    {
        if (lastMap[k] != mn[k])
            sameMap = false;
        if (mn[k] == '\0')
            break;
    }
    if (!sameMap)
    {
        int k = 0;
        for (; mn[k] != '\0' && k < 63; ++k)
            lastMap[k] = mn[k];
        lastMap[k] = '\0';
        published = false;
    }
    if (published)
        return;

    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    float wsx = *reinterpret_cast<volatile float *>(cgBase + 0x4e488);
    float wsy = *reinterpret_cast<volatile float *>(cgBase + 0x4e48c);
    if (wsx == 0.0f || wsy == 0.0f)
        return; // compass bounds not loaded yet this frame -- retry next frame

    float wox = *reinterpret_cast<volatile float *>(cgBase + 0x4e480);
    float woy = *reinterpret_cast<volatile float *>(cgBase + 0x4e484);
    float nx = *reinterpret_cast<volatile float *>(cgBase + 0x4e478);
    float ny = *reinterpret_cast<volatile float *>(cgBase + 0x4e474);

    char cmd[320];
    sprintf_s(cmd,
              "set caster_wox %f;set caster_woy %f;set caster_wsx %f;set caster_wsy %f;"
              "set caster_nx %f;set caster_ny %f\n",
              wox, woy, wsx, wsy, nx, ny);
    Cbuf_AddText(0, cmd);
    published = true;
}

void DrawBranding()
{
    const char *brandingWithBuild = branding::GetBrandingString();

    static Font_s *font = R_RegisterFont("fonts/consoleFont");
    float color[4] = {1.0, 1.0, 1.0, 0.4};

    R_AddCmdDrawText(brandingWithBuild, 256, font, 10, 20, 1.0, 1.0, 0.0, color, 0);
}

Detour UI_DrawBuildNumber_Detour;

// v126: string dvars are registered from Events::OnDvarInit (a detour on the
// engine's Com_InitDvars, 0x82236990), NOT from cg::cg(). See the header block.
// Registering a string dvar at DLL_PROCESS_ATTACH hangs the boot on Xenia
// because Dvar_RegisterString -> Dvar_CopyString -> SL_GetString enters a
// critical section the engine has not initialised yet.
void RegisterStringDvars()
{
#if XN_DEFER_STRINGS
    DbgPrint("[cgdvar] deferred string dvars: BEGIN\n");
    XN_DV("ct_camo");
    Dvar_RegisterString("ct_camo", "", DVAR_FLAG_NONE,
        "Class-table camo material name (GSC publishes; empty = none/grey)");

    XN_DV("caster_stats");
    Dvar_RegisterString("caster_stats", "", DVAR_FLAG_NONE,
        "10 pipe-separated stat row strings (rows 0-4 allies col, 5-9 axis col); empty = off");

    XN_DV("caster_hp");
    Dvar_RegisterString("caster_hp", "", DVAR_FLAG_NONE,
        "v60: 10 pipe fields, int hp 1-100 per visible bar, empty = hidden");

    XN_DV("caster_bar_rgb1");
    Dvar_RegisterString("caster_bar_rgb1", "0.25 0.5 0.95", DVAR_FLAG_NONE,
        "v60: allies bar color, r g b floats");

    XN_DV("caster_bar_rgb2");
    Dvar_RegisterString("caster_bar_rgb2", "0.9 0.2 0.2", DVAR_FLAG_NONE,
        "v60: axis bar color, r g b floats");

    XN_DV("caster_weap");
    Dvar_RegisterString("caster_weap", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, loadout-primary token per row (empty = no player)");
    XN_DV("caster_equip");
    Dvar_RegisterString("caster_equip", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, lethal/tactical per row (e.g. Frag/Flash)");
    XN_DV("caster_rk");
    Dvar_RegisterString("caster_rk", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, round kills per row; trailing '!' = green +1 flash");
    XN_DV("caster_dead");
    Dvar_RegisterString("caster_dead", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, '1' = occupied-but-dead row (death graphic slot)");
    XN_DV("caster_death_img");
    Dvar_RegisterString("caster_death_img", "hud_status_dead", DVAR_FLAG_NONE,
        "v130: material name for the death graphic drawn over a dead row");
    XN_DV("caster_icon_frag");
    Dvar_RegisterString("caster_icon_frag", "hud_frag_grenade", DVAR_FLAG_NONE,
        "v130: material for the lethal (frag) equipment icon");
    XN_DV("caster_icon_flash");
    Dvar_RegisterString("caster_icon_flash", "hud_flash_grenade", DVAR_FLAG_NONE,
        "v130: material for the flash tactical equipment icon");
    XN_DV("caster_icon_smoke");
    Dvar_RegisterString("caster_icon_smoke", "hud_smoke_grenade", DVAR_FLAG_NONE,
        "v130: material for the smoke tactical equipment icon");
    XN_DV("caster_t1_logo");
    Dvar_RegisterString("caster_t1_logo", "", DVAR_FLAG_NONE,
        "v132: material name for the allies (team1) header logo");
    XN_DV("caster_t2_logo");
    Dvar_RegisterString("caster_t2_logo", "", DVAR_FLAG_NONE,
        "v132: material name for the axis (team2) header logo");

    XN_DV("caster_imginfo");
    caster_imginfo = Dvar_RegisterString("caster_imginfo", "", DVAR_FLAG_NONE,
        "Image name to probe on screen (dims/format readout); empty = off");

    XN_DV("cg_scoreboardLabel_Score");
    cg_scoreboardLabel_Score = Dvar_RegisterString("cg_scoreboardLabel_Score", "", DVAR_FLAG_NONE,
                                                   "Override label for 'Score' column on scoreboard");

    XN_DV("cg_scoreboardLabel_Kills");
    cg_scoreboardLabel_Kills = Dvar_RegisterString("cg_scoreboardLabel_Kills", "", DVAR_FLAG_NONE,
                                                   "Override label for 'Kills' column on scoreboard");

    XN_DV("cg_scoreboardLabel_Assists");
    cg_scoreboardLabel_Assists = Dvar_RegisterString("cg_scoreboardLabel_Assists", "", DVAR_FLAG_NONE,
                                                     "Override label for 'Assists' column on scoreboard");

    XN_DV("cg_scoreboardLabel_Deaths");
    cg_scoreboardLabel_Deaths = Dvar_RegisterString("cg_scoreboardLabel_Deaths", "", DVAR_FLAG_NONE,
                                                    "Override label for 'Deaths' column on scoreboard");
    DbgPrint("[cgdvar] deferred string dvars: END\n");
#endif
}

void UI_DrawBuildNumber_Hook(const int localClientNum)
{
    (void)localClientNum;

    DrawBranding();

    // v24: DrawNativeSpecCompass() REMOVED from this hook. Two reasons, both
    // proven: (1) UI_DrawBuildNumber does not fire during plain spectate, so
    // it can never be the spec draw site (v22 failure); (2) it DOES fire in
    // the main menu and gameplay, so with compass_native enabled it was the
    // "radar everywhere" leak. The spec draw now lives in
    // R_DrawStretchPic_Hook, triggered by the GSC scMap blit itself.

    // Omit the original build number drawing
    // UI_DrawBuildNumber_Detour.GetOriginal<decltype(UI_DrawBuildNumber)>()
}

Detour UI_SafeTranslateString_Detour;

const char *UI_SafeTranslateString_Hook(char *reference)
{
    if (_ReturnAddress() == (void *)0x822FDDDC) // CG_DrawScoreboard_ListColumnHeaders -> UI_SafeTranslateString
    {
        if (strcmp(reference, "CGAME_SB_SCORE") == 0)
        {
            const auto val = Dvar_GetString("cg_scoreboardLabel_Score");
            if (val && *val)
                return val;
        }
        else if (strcmp(reference, "CGAME_SB_KILLS") == 0)
        {
            const char *val = Dvar_GetString("cg_scoreboardLabel_Kills");
            if (val && *val)
                return val;
        }
        else if (strcmp(reference, "CGAME_SB_ASSISTS") == 0)
        {
            const char *val = Dvar_GetString("cg_scoreboardLabel_Assists");
            if (val && *val)
                return val;
        }
        else if (strcmp(reference, "CGAME_SB_DEATHS") == 0)
        {
            const char *val = Dvar_GetString("cg_scoreboardLabel_Deaths");
            if (val && *val)
                return val;
        }
    }

    return UI_SafeTranslateString_Detour.GetOriginal<decltype(UI_SafeTranslateString)>()(reference);
}

Detour Menus_OpenByName_Detour;

void Menus_OpenByName_Hook(UiContext *dc, const char *menuName)
{
    if (strcmp(menuName, "settings_map_splitscreen") == 0)
        // Splitscreen map list only contains a subset of maps
        // Opening the full map settings menu allows selecting any map
        Menus_OpenByName_Detour.GetOriginal<decltype(Menus_OpenByName)>()(dc, "settings_map");
    else
        Menus_OpenByName_Detour.GetOriginal<decltype(Menus_OpenByName)>()(dc, menuName);

    // Increase the maximum number of clients in xboxlive private match and systemlink from 18 > 24
    if (strcmp(menuName, "menu_xboxlive_privatelobby") == 0)
    {
        Cbuf_AddText(0, "set party_maxplayers 24");
    }
    else if (strcmp(menuName, "menu_gamesetup_systemlink") == 0)
    {
        Cbuf_AddText(0, "set sv_maxclients 24");
    }
}


static const float colorWhiteRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};

void CG_DrawPlayerInfo()
{
    auto ps = CG_GetPredictedPlayerState(0);
    int speed2D = static_cast<int>(sqrtf(ps->velocity[0] * ps->velocity[0] + ps->velocity[1] * ps->velocity[1]));

    char buff[256];
    sprintf_s(buff,
              "x: %.6f\n"
              "y: %.6f\n"
              "z: %.6f\n"
              "pitch: %.6f\n"
              "yaw: %.6f\n"
              "speed: %d\n",
              ps->origin[0], ps->origin[1], ps->origin[2], ps->viewangles[0], ps->viewangles[1], speed2D);

    static Font_s *consoleFont = R_RegisterFont("fonts/consoleFont");
    const float x = 10.f * scrPlaceFullUnsafe.scaleVirtualToFull[0];
    const float y = 50.f;

    R_AddCmdDrawText(buff, 256, consoleFont, x, y, 1.0, 1.0, 0.0, colorWhiteRGBA, 0);
}

// Engine's own "valid followed player" test, lifted from Function_8231E070's
// (ValidFollowedPlayer removed in v27 -- falsified by NDIAG, see DrawNativeSpecCompass)

// Native compass actor-blip drawer. Function_82322868 loops the compass-actor
// array (24 slots, engine-filled every frame from the snapshot) and draws BOTH
// teams (friendly arrows + enemy dots). v24: this is the SHIPPING blip drawer,
// fired from R_DrawStretchPic_Hook.
typedef void (*CompassDrawActors_fn_t)(int, int, void *, void *, float *);
static CompassDrawActors_fn_t const CompassDrawActors_fn =
    reinterpret_cast<CompassDrawActors_fn_t>(0x82322868u);

// v39: native viewed-player arrow drawer (ownerdraw 0xb7 case in dispatcher
// 82307B28). Mode 1 projects the FOLLOWED position cg+0x478e0 through the
// engine's own projector (FUN_82323740), rotates by refdef yaw cg+0x4b964
// (per-frame smooth, unlike the snapshot-stepped entity yaw), sizes from the
// native compass dvars, draws via the icon wrapper 82318A88. Args mirror the
// dispatcher call: r3 client, r4 mode, r5 scratch, r6 rect, r7 material,
// r8 color (alpha read at +0xc).
typedef void (*CompassDrawPlayer_fn_t)(int, int, void *, void *, int, float *);
static CompassDrawPlayer_fn_t const CompassDrawPlayer_fn =
    reinterpret_cast<CompassDrawPlayer_fn_t>(0x82324C08u);

// R_RegisterMaterial(type, name) -> handle. type 4 = 2D/UI material.
typedef int (*R_RegisterMaterial_fn_t)(int, const char *);
static R_RegisterMaterial_fn_t const R_RegisterMaterial_fn =
    reinterpret_cast<R_RegisterMaterial_fn_t>(0x822A0298u);

// v41: STRICT material resolve. The v36 sentinel is RETIRED -- evidence
// (default-material blobs at Crash bomb sites, wrong player icon) shows
// R_RegisterMaterial creates a DISTINCT default-backed handle per unknown
// name, so it matches neither 0 nor a probe sentinel. Instead verify the
// resolved Material's own name: iw3 Material.info.name sits at +0; a
// default-backed material carries its own name, not the requested one.
static int ResolveMaterialStrict(const char *name)
{
    const int h = R_RegisterMaterial_fn(4, name);
    if (h == 0)
        return 0;
    const char *matName = *reinterpret_cast<const char *const volatile *>(h);
    if (matName == nullptr || strcmp(matName, name) != 0)
        return 0;
    return h;
}
// Compass projection (82323E28): fills oA,oB,oC,oD = x,y,w,h.
typedef void (*CompassProject_fn_t)(int, int, void *, void *, float *, float *, float *, float *);
static CompassProject_fn_t const CompassProject_fn =
    reinterpret_cast<CompassProject_fn_t>(0x82323E28u);
// Per-client compass matrix transform (822b36e8).
typedef void (*CompassMatrixXform_fn_t)(float *, float *, float *, float *, float *, int, int);
static CompassMatrixXform_fn_t const CompassMatrixXform_fn =
    reinterpret_cast<CompassMatrixXform_fn_t>(0x822B36E8u);
// R_DrawStretchPic pointer: HOISTED above DrawCasterBars (v61 build
// fix) -- single definition now lives there.

struct compassRectDef_s
{
    float x;
    float y;
    float w;
    float h;
    int horzAlign;
    int vertAlign;
};

static bool CompassMatrixReady()
{
    const volatile float *m = reinterpret_cast<volatile float *>(0x8246F308u);
    float a = m[0];
    float b = m[1];
    if (a != a || b != b) // NaN
        return false;
    if (a == 0.0f && b == 0.0f)
        return false;
    return true;
}

// v46: ALL material-handle caches are process-lifetime statics, but
// material handles are per-map-load pointers. After a map change the old
// pointers dangle; on Xenia the deterministic allocator often hands the
// same addresses back (so stale handles "work"), until a different map
// order shifts the pool -- then every cached handle is garbage, the blit
// match never fires again, and the whole overlay is dead until process
// restart. That is the "infected session" / "random per-map" failure
// class. Fix: a 4s refresh tick (in OnCG_DrawActive) zeroes every cache
// and lazy re-resolution repopulates them. Worst case: icons blank for a
// few seconds after map load.
static char s_mapMatLastName[160] = {0};
static int s_mapMatHandle = 0;
static int s_pingMat = 0;           // hoisted from DrawEnemyDots (v46)
static int s_playerArrowMat = -2;   // hoisted; -2 unprobed, 0 none found

static int RegisterCompassMapMaterial()
{
    const char *mn = Dvar_GetString("mapname");
    if (mn == nullptr || mn[0] == '\0')
        return 0;

    char name[160];
    const char prefix[] = "compass_map_";
    int i = 0;
    for (; prefix[i] != '\0'; ++i)
        name[i] = prefix[i];
    int j = 0;
    for (; mn[j] != '\0' && i < 159; ++j, ++i)
        name[i] = mn[j];
    name[i] = '\0';

    bool same = (s_mapMatHandle != 0);
    for (int k = 0; same && k <= i; ++k)
        if (s_mapMatLastName[k] != name[k])
            same = false;
    if (same)
        return s_mapMatHandle;

    s_mapMatHandle = R_RegisterMaterial_fn(4, name);
    for (int k = 0; k <= i; ++k)
        s_mapMatLastName[k] = name[k];
    return s_mapMatHandle;
}

static void DrawNativeSpecMap(int mode, void *scratch, void *rect, int horzAlign, int vertAlign)
{
    s_lastMapBlitFrame = s_frameCounter; // v47: overlay is live this frame
    int handle = RegisterCompassMapMaterial();
    if (handle == 0)
        return;

    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    float *matrix = reinterpret_cast<float *>(0x8246F308u);

    float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
    CompassProject_fn(mode, cgBase, scratch, rect, &a, &b, &c, &d);
    CompassMatrixXform_fn(matrix, &a, &b, &c, &d, horzAlign, vertAlign);

    static const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    R_DrawStretchPic_fn(a, b, c, d, 0.0f, 0.0f, 1.0f, 1.0f, white, handle);
}

// v21 caster radar DLL draw -- INERT (caster_dots default OFF in v24). Kept as
// an A/B fallback alongside the native blips.
static int s_whiteMat = 0;

// v32: native-styled arrows for our own blips. The engine's per-actor icon
// chain bottoms out in Function_8216B420(corners[8], color[4], material):
// four screen-space corner pairs, color, material -- rotation is just corner
// math, done by the caller (82318A88 via sin/cos). We call the bottom of the
// chain directly with the engine's own arrow material
// ("compassping_friendly_mp", the actor icon; its firing/yelling variants are
// the overlay handles the drawer uses) and OUR color: red for enemies,
// yellow for the followed player. NOTE: the old "compassping_* draws blank"
// retirement was about GSC setShader (hudelem shader pool); DLL-side
// R_RegisterMaterial is the path compass_map_* already resolves through.
typedef void (*R_DrawRotQuad_fn_t)(const float *corners8, const float *color4, int material);
static R_DrawRotQuad_fn_t const R_DrawRotQuad_fn =
    reinterpret_cast<R_DrawRotQuad_fn_t>(0x8216B420u);

static int s_arrowMat = 0;

// yawDeg: actor world yaw. Screen rotation = mapNorthRef (cg+0x4e470, the
// same reference the engine drawer subtracts actor yaw from) minus yawDeg.
// ASSUMPTION flagged: corner order TL,TR,BR,BL -- if the arrow renders
// mirrored/flipped in-game, the order is permuted (cosmetic, one-line fix).
static void DrawNativeArrow(float cx, float cy, float size, float yawDeg, const float *color)
{
    if (s_arrowMat == 0)
        s_arrowMat = R_RegisterMaterial_fn(4, "compassping_friendly_mp");
    if (s_arrowMat == 0)
        return;

    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    float northRef = *reinterpret_cast<volatile float *>(cgBase + 0x4e470);

    const float deg2rad = 0.017453292f;
    float a = (northRef - yawDeg) * deg2rad;
    float sa = sinf(a);
    float ca = cosf(a);
    float h = size * 0.5f;

    // unrotated corners relative to center: TL(-h,-h) TR(h,-h) BR(h,h) BL(-h,h)
    float c[8];
    c[0] = cx + (-h * ca - -h * sa); c[1] = cy + (-h * sa + -h * ca);
    c[2] = cx + ( h * ca - -h * sa); c[3] = cy + ( h * sa + -h * ca);
    c[4] = cx + ( h * ca -  h * sa); c[5] = cy + ( h * sa +  h * ca);
    c[6] = cx + (-h * ca -  h * sa); c[7] = cy + (-h * sa +  h * ca);

    R_DrawRotQuad_fn(c, color, s_arrowMat);
}

// v54: caster-only native arrow sizing. v99/v100 set the cg_hudMap*
// engine dvars from GSC, which leaked the big icons into every other
// mode-1 surface (they are global client dvars). Instead the size
// values are swapped in ONLY around our two native draw calls and
// restored immediately after: the mode-1 size code reads the dvar
// value (+0xc) through four fixed pointer slots -- actors w/h via
// 0x823E0418/0x823E03EC (823239A8 mode!=0), player arrow w/h via
// 0x823E03CC/0x823E0464 (82324C08 mode 1). Same-thread, same-call
// save/write/restore: no other surface can observe the big values.
static const uint32_t kArrowDvarSlots[4] = {
    0x823E0418u, 0x823E03ECu, // actor blip w, h
    0x823E03CCu, 0x823E0464u, // player arrow w, h
};

static float ArrowSizePush(int slot, float newVal)
{
    const uint32_t dv = *reinterpret_cast<volatile uint32_t *>(kArrowDvarSlots[slot]);
    if (dv == 0)
        return -1.0f;
    volatile float *val = reinterpret_cast<volatile float *>(dv + 0xc);
    const float old = *val;
    *val = newVal;
    return old;
}

static void ArrowSizePop(int slot, float oldVal)
{
    if (oldVal < 0.0f)
        return;
    const uint32_t dv = *reinterpret_cast<volatile uint32_t *>(kArrowDvarSlots[slot]);
    if (dv != 0)
        *reinterpret_cast<volatile float *>(dv + 0xc) = oldVal;
}

static void DrawCasterDotsFrom(const char *blipDvar, const float *dotColor, bool nativePing,
                               int mode, void *scratch, void *rect, int horzAlign, int vertAlign)
{
    if (s_whiteMat == 0)
        s_whiteMat = R_RegisterMaterial_fn(4, "white");
    if (s_whiteMat == 0)
        return;

    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    float *matrix = reinterpret_cast<float *>(0x8246F308u);

    float ox = 0.0f, oy = 0.0f, ow = 0.0f, oh = 0.0f;
    CompassProject_fn(mode, cgBase, scratch, rect, &ox, &oy, &ow, &oh);

    float nX = *reinterpret_cast<volatile float *>(cgBase + 0x4e478);
    float nY = *reinterpret_cast<volatile float *>(cgBase + 0x4e474);
    float wOx = *reinterpret_cast<volatile float *>(cgBase + 0x4e480);
    float wOy = *reinterpret_cast<volatile float *>(cgBase + 0x4e484);
    float wW = *reinterpret_cast<volatile float *>(cgBase + 0x4e488);
    float wH = *reinterpret_cast<volatile float *>(cgBase + 0x4e48c);
    if (wW == 0.0f || wH == 0.0f)
        return;

    float ds = static_cast<float>(caster_dot_size->current.integer);

    // v31: the dvar carries CLIENT IDS, not positions. GSC keeps the slow,
    // authoritative filtering (team / alive via sessionstate+health, 4Hz);
    // positions are resolved HERE every frame from cg_entities (base ptr at
    // 0x823F5054[client0], stride 0x1d0, origin x/y at +0x1c/+0x20, entity
    // type at +0xc4 == 1 for players; player entityNum == clientNum). This
    // removes the 4Hz dot tick -- dots now move per frame like the arrows.
    const int entBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F5054u));
    if (entBase == 0)
        return;

    const char *b = Dvar_GetString(blipDvar);
    while (b != nullptr && *b != '\0')
    {
        int id = atoi(b);
        while (*b != '\0' && *b != ' ')
            ++b;
        while (*b == ' ')
            ++b;
        if (id < 0 || id > 63)
            continue;
        const int ent = entBase + id * 0x1d0;
        if (*reinterpret_cast<volatile int *>(ent + 0xc4) != 1)
            continue;
        float px = *reinterpret_cast<volatile float *>(ent + 0x1c);
        float py = *reinterpret_cast<volatile float *>(ent + 0x20);

        float dx = px - wOx, dy = py - wOy;
        float u = (nX * dx - nY * dy) / wW;
        float v = -(nY * dx + nX * dy) / wH;
        if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
            continue;

        // v37: the game's own red ping texture ("compassping_enemy", in the
        // xex string table) instead of a flat tinted square -- the native
        // UAV-dot look. Texture carries its own red; tint stays the caller's
        // color so the rare freecam ally pass can still tint. Soft-edged
        // texture reads smaller than its quad, so 2x the square size.
        // Sentinel-guarded; flat square is the fallback, never a yellow blob.
        if (s_pingMat == 0)
        {
            const int m = ResolveMaterialStrict("compassping_enemy");
            s_pingMat = (m != 0) ? m : s_whiteMat;
        }
        const bool usePing = nativePing && s_pingMat != s_whiteMat;
        const int dotMat = usePing ? s_pingMat : s_whiteMat;
        const float sz = usePing ? ds * 2.0f : ds;
        float acx = ox + u * ow, acy = oy + v * oh;
        float qx = acx - sz * 0.5f, qy = acy - sz * 0.5f, qw = sz, qh = sz;
        CompassMatrixXform_fn(matrix, &qx, &qy, &qw, &qh, horzAlign, vertAlign);
        static const float pingWhite[4] = {1.0f, 1.0f, 1.0f, 1.0f};
        const float *tint = usePing ? pingWhite : dotColor;
        R_DrawStretchPic_fn(qx, qy, qw, qh, 0.0f, 0.0f, 1.0f, 1.0f, tint, dotMat);
    }

    float fdx = *reinterpret_cast<volatile float *>(cgBase + 0x478e0) - wOx;
    float fdy = *reinterpret_cast<volatile float *>(cgBase + 0x478e4) - wOy;
    float fu = (nX * fdx - nY * fdy) / wW;
    float fv = -(nY * fdx + nX * fdy) / wH;
    if (fu >= 0.0f && fu <= 1.0f && fv >= 0.0f && fv <= 1.0f)
    {
        float yellow[4] = {1.0f, 0.85f, 0.1f, 1.0f};
        float fcx = ox + fu * ow, fcy = oy + fv * oh;
        const bool wantArrow = (caster_arrows != nullptr && caster_arrows->current.enabled);

        // v39: NATIVE viewed-player arrow -- the exact menu-compass look,
        // engine-projected and refdef-yaw-rotated every frame. The arrow
        // material is menu-defined (no name in the xex string table), so
        // probe candidates once, sentinel-guarded; white tint preserves the
        // texture's own yellow. All probes missing -> the previous
        // hand-rotated arrow stays as fallback.
        // v41: probe list RETIRED (one of the loose names resolved to a
        // wrong/default-backed material -> "unidentified icon"). Single
        // known material: compassping_player, the stock minimap self-arrow
        // (white texture), strict-verified by name, tinted yellow.
        if (s_playerArrowMat == -2)
            s_playerArrowMat = ResolveMaterialStrict("compassping_player");

        if (wantArrow && s_playerArrowMat != 0)
        {
            static float arrowYellow[4] = {1.0f, 0.85f, 0.1f, 1.0f};
            arrowYellow[3] = 1.0f; // alpha read at +0xc; mode 1 skips the fade
            const float ps = static_cast<float>(
                (caster_arrow_player != nullptr) ? caster_arrow_player->current.integer : 44);
            const float opw = ArrowSizePush(2, ps);
            const float oph = ArrowSizePush(3, ps);
            CompassDrawPlayer_fn(0, mode, scratch, rect, s_playerArrowMat, arrowYellow);
            ArrowSizePop(2, opw);
            ArrowSizePop(3, oph);
        }
        else if (wantArrow)
        {
            // fallback: snapshot-yaw hand-rotated arrow (pre-v39 path)
            int snap2 = *reinterpret_cast<volatile int *>(cgBase + 0x24);
            int vc = (snap2 != 0) ? *reinterpret_cast<volatile int *>(snap2 + 0xec) : -1;
            float fyaw = 0.0f;
            bool haveYaw = false;
            if (vc >= 0 && vc <= 63 && entBase != 0)
            {
                const int vent = entBase + vc * 0x1d0;
                if (*reinterpret_cast<volatile int *>(vent + 0xc4) == 1)
                {
                    fyaw = *reinterpret_cast<volatile float *>(vent + 0x44);
                    haveYaw = true;
                }
            }
            if (haveYaw)
            {
                DrawNativeArrow(fcx, fcy, ds * 2.6f, fyaw, yellow);
            }
            else
            {
                float fs = ds * 1.6f;
                float fqx = fcx - fs * 0.5f, fqy = fcy - fs * 0.5f, fqw = fs, fqh = fs;
                CompassMatrixXform_fn(matrix, &fqx, &fqy, &fqw, &fqh, horzAlign, vertAlign);
                R_DrawStretchPic_fn(fqx, fqy, fqw, fqh, 0.0f, 0.0f, 1.0f, 1.0f, yellow, s_whiteMat);
            }
        }
    }
}

static void DrawCasterDots(int mode, void *scratch, void *rect, int horzAlign, int vertAlign)
{
    static const float red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
    DrawCasterDotsFrom("caster_blips", red, true, mode, scratch, rect, horzAlign, vertAlign);
}

// v29 enemy radar layer. The engine fills the 24-slot compass actor array from
// the FOLLOWED player's compass view: teammates always, enemies only under
// UAV (see the 82322868 annotation). Forcing g_compassShowEnemies is a
// server-wide radar leak (retired, v52). So the enemy team is drawn by us:
// GSC publishes both teams' world positions (caster_blips_al / caster_blips_ax,
// refreshed each radar tick), and we pick the list OPPOSITE to the followed
// player's team -- read from the same per-client clientinfo block the native
// drawer gates on: clientIdx = *(cg+0x24)+0xec, team = clientinfo+0xe8f84
// (stride 0x4e4 from cg base; 1=axis, 2=allies, 0/3 invalid).
static void DrawEnemyDots(int mode, void *scratch, void *rect, int horzAlign, int vertAlign)
{
    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
    int snap = *reinterpret_cast<volatile int *>(cgBase + 0x24);
    if (snap == 0)
        return;
    int clientIdx = *reinterpret_cast<volatile int *>(snap + 0xec);
    if (clientIdx < 0 || clientIdx > 63)
        return;
    int info = clientIdx * 0x4e4 + cgBase;
    int team = 0;
    if (*reinterpret_cast<volatile int *>(info + 0xe8f58) != 0)
        team = *reinterpret_cast<volatile int *>(info + 0xe8f84);

    static const float red[4] = {1.0f, 0.15f, 0.15f, 1.0f};
    static const float green[4] = {0.25f, 0.9f, 0.3f, 1.0f};

    if (team == 1)      // following axis -> enemies are allies
    {
        DrawCasterDotsFrom("caster_blips_al", red, true, mode, scratch, rect, horzAlign, vertAlign);
    }
    else if (team == 2) // following allies -> enemies are axis
    {
        DrawCasterDotsFrom("caster_blips_ax", red, true, mode, scratch, rect, horzAlign, vertAlign);
    }
    else
    {
        // v30: freecam (viewed client is the spectating host, team 0/3). The
        // native drawer's own gate blanks the arrows here BY DESIGN -- there
        // is no followed compass view to fill the actor array from. So in
        // freecam we draw BOTH teams from the GSC blip feed: allies green,
        // axis red. Following someone returns to native arrows + enemy reds.
        DrawCasterDotsFrom("caster_blips_al", green, false, mode, scratch, rect, horzAlign, vertAlign);
        DrawCasterDotsFrom("caster_blips_ax", red, true, mode, scratch, rect, horzAlign, vertAlign);
    }
}

// v34 objective icons. GSC publishes "x y material " triples in caster_objs
// once per map (bomb sites / dom flags / hq radios; compass_waypoint_*
// materials are precached by the gametype scripts, so R_RegisterMaterial
// resolves them by name -- a wrong name returns 0 and that icon is silently
// skipped). Projection identical to the player blips.
static void DrawObjectiveIcons(int mode, void *scratch, void *rect, int horzAlign, int vertAlign)
{
    int cgBase = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));

    float ox = 0.0f, oy = 0.0f, ow = 0.0f, oh = 0.0f;
    CompassProject_fn(mode, cgBase, scratch, rect, &ox, &oy, &ow, &oh);

    float nX = *reinterpret_cast<volatile float *>(cgBase + 0x4e478);
    float nY = *reinterpret_cast<volatile float *>(cgBase + 0x4e474);
    float wOx = *reinterpret_cast<volatile float *>(cgBase + 0x4e480);
    float wOy = *reinterpret_cast<volatile float *>(cgBase + 0x4e484);
    float wW = *reinterpret_cast<volatile float *>(cgBase + 0x4e488);
    float wH = *reinterpret_cast<volatile float *>(cgBase + 0x4e48c);
    if (wW == 0.0f || wH == 0.0f)
        return;

    float *matrix = reinterpret_cast<float *>(0x8246F308u);
    // v52: decoupled from caster_dot_size (was x2.6 of it -- the v98 dot
    // bump ballooned every objective icon incl. the bomb). Absolute size.
    const float iconSize = static_cast<float>(
        (caster_obj_size != nullptr) ? caster_obj_size->current.integer : 24);
    static const float white[4] = {1.0f, 1.0f, 1.0f, 1.0f};

    const char *b = Dvar_GetString("caster_objs");
    while (b != nullptr && *b != '\0')
    {
        float px = static_cast<float>(atof(b));
        while (*b != '\0' && *b != ' ') ++b;
        while (*b == ' ') ++b;
        if (*b == '\0') break;
        float py = static_cast<float>(atof(b));
        while (*b != '\0' && *b != ' ') ++b;
        while (*b == ' ') ++b;
        if (*b == '\0') break;
        char name[64];
        int k = 0;
        while (*b != '\0' && *b != ' ' && k < 63)
            name[k++] = *b++;
        name[k] = '\0';
        while (*b == ' ') ++b;

        // v44: a bare "_a"/"_b" token is an SD site label (gsc v78+); pick
        // the shield per the FOLLOWED team like the native compass does --
        // red target when following the attacking team, green defend
        // otherwise (incl. freecam). caster_atk carries the engine team
        // name of the attackers; clientinfo team ints are 1=axis 2=allies.
        char composed[64];
        const char *drawName = name;

        // v50: '&<entnum>' = bomb tracked at a LIVE entity (the carrier).
        // The published x/y are only a fallback -- the entity position is
        // read here EVERY FRAME from cg_entities (same base/stride/type
        // check as the blips: 0x823F5054, stride 0x1d0, origin +0x1c/
        // +0x20, type +0xc4 == 1), so the icon moves as smoothly as the
        // arrows instead of teleporting on the 1s GSC republish.
        if (name[0] == '&')
        {
            int en = 0;
            for (int d = 1; name[d] >= '0' && name[d] <= '9'; ++d)
                en = en * 10 + (name[d] - '0');
            const int entBase2 = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F5054u));
            if (entBase2 != 0 && en >= 0 && en <= 63)
            {
                const int ent = entBase2 + en * 0x1d0;
                if (*reinterpret_cast<volatile int *>(ent + 0xc4) == 1)
                {
                    px = *reinterpret_cast<volatile float *>(ent + 0x1c);
                    py = *reinterpret_cast<volatile float *>(ent + 0x20);
                }
            }
            drawName = "waypoint_bomb";
        }

        // v47: '!' prefix = PLANTED site label from the sd publisher
        // ("!a"/"!b"). Per the followed team, like the bare-label path:
        // following the attacking team -> green lettered DEFEND (they
        // protect the bomb), otherwise -> red lettered DEFUSE. Both
        // material families precached by sd.gsc.
        bool plantedTok = (name[0] == '!');
        // v48/v49: team tokens. First char picks the pair, the digit is
        // the relevant team's clientinfo int (1=axis, 2=allies), then an
        // optional letter. Following that team -> first material, else
        // second. All on the waypoint_* art family -- every variant is
        // precached by its own gametype (the compass_* lettered twins
        // are NOT, e.g. dom never precaches compass capture letters).
        //   '@' owned site (sab):    defend / target
        //   '#' owned site (koth):   defend / capture
        //   '$' owned flag (dom):    defend / captureneutral
        //   '%' planted-by (sab):    defend / defuse
        // Freecam/invalid tm takes the second (enemy-view) material.
        const bool ownedTok = (name[0] == '@' || name[0] == '#' || name[0] == '$' || name[0] == '%');
        if (plantedTok || ownedTok || name[0] == '_')
        {
            int atkTeam = 0;
            const char *atk = Dvar_GetString("caster_atk");
            if (atk != nullptr)
            {
                if (atk[0] == 'a' && atk[1] == 'x')
                    atkTeam = 1;
                else if (atk[0] == 'a' && atk[1] == 'l')
                    atkTeam = 2;
            }
            int tm = 0;
            {
                const int snapO = *reinterpret_cast<volatile int *>(cgBase + 0x24);
                if (snapO != 0)
                {
                    const int ciO = *reinterpret_cast<volatile int *>(snapO + 0xec);
                    if (ciO >= 0 && ciO <= 63)
                    {
                        const int infoO = ciO * 0x4e4 + cgBase;
                        if (*reinterpret_cast<volatile int *>(infoO + 0xe8f58) != 0)
                            tm = *reinterpret_cast<volatile int *>(infoO + 0xe8f84);
                    }
                }
            }
            const bool followingAttack = (atkTeam != 0 && tm == atkTeam);
            if (ownedTok)
            {
                const int ownerTeam = name[1] - '0';
                const bool owner = (ownerTeam == 1 || ownerTeam == 2) && (tm == ownerTeam);
                const char *base = "waypoint_defend";
                if (!owner)
                {
                    if (name[0] == '@')
                        base = "waypoint_target";
                    else if (name[0] == '#')
                        base = "waypoint_capture";
                    else if (name[0] == '$')
                        base = "waypoint_captureneutral";
                    else
                        base = "waypoint_defuse";
                }
                if (name[2] != '\0')
                    sprintf_s(composed, sizeof(composed), "%s_%s", base, name + 2);
                else
                    sprintf_s(composed, sizeof(composed), "%s", base);
            }
            else if (plantedTok)
            {
                char lbl[8];
                lbl[0] = '_';
                int li = 0;
                for (; name[1 + li] != '\0' && li < 6; ++li)
                    lbl[1 + li] = name[1 + li];
                lbl[1 + li] = '\0';
                // v49: waypoint_* family (defend_a/_b, defuse_a/_b are
                // precached by sd.gsc; the compass_* twins also are, but
                // one family keeps the map art consistent).
                sprintf_s(composed, sizeof(composed), "%s%s",
                          followingAttack ? "waypoint_defend" : "waypoint_defuse", lbl);
            }
            else
            {
                sprintf_s(composed, sizeof(composed), "%s%s",
                          followingAttack ? "compass_waypoint_target" : "compass_waypoint_defend", name);
            }
            drawName = composed;
        }

        // v41: strict name-verified resolve (v36 sentinel retired -- it
        // never matched, see ResolveMaterialStrict).
        const int mat = ResolveMaterialStrict(drawName);
        if (mat == 0)
            continue;

        float dx = px - wOx, dy = py - wOy;
        float u = (nX * dx - nY * dy) / wW;
        float v = -(nY * dx + nX * dy) / wH;
        if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f)
            continue;

        float qx = ox + u * ow - iconSize * 0.5f, qy = oy + v * oh - iconSize * 0.5f;
        float qw = iconSize, qh = iconSize;
        CompassMatrixXform_fn(matrix, &qx, &qy, &qw, &qh, horzAlign, vertAlign);
        R_DrawStretchPic_fn(qx, qy, qw, qh, 0.0f, 0.0f, 1.0f, 1.0f, white, mat);
    }
}

// v28 geometry fix. v27 arrows drew but landed outside the scMap: the rect
// dvars went through hudelem-independent placement (virtual coords + align
// enum) while the scMap hudelem has its own placement -- two pipelines, two
// rects. Ghidra: FUN_822b36e8 align case 5 is a pure identity (skips every
// transform), and the R_DrawStretchPic hook already receives the scMap blit's
// FINAL screen rect. So we feed that rect straight through with align 5/5 --
// map and arrows then share one transform chain and land inside the scMap
// quad by construction. CompassProject (82323E28) aspect-fits the world
// aspect into the rect + insets the border; that reshape applies identically
// to the native map bg and the arrows, so they stay mutually aligned. The
// compass_native_x/y/size/align dvars are inert as of v28.
static void DrawNativeSpecCompass(float bx, float by, float bw, float bh)
{
    if (compass_native == nullptr || !compass_native->current.enabled)
        return;
    // v27: ValidFollowedPlayer gate REMOVED. NDIAG h=213 f=213 m=0 d=0 while
    // actively following proved the 0x849F3664 followedSlot chain is wrong
    // (hypothesis from a prior session, never validated). The gate guarded
    // nothing: the draw never uses the followed slot -- CompassDrawActors
    // reads the engine-filled snapshot actor array with its own guards.
    if (!CompassMatrixReady())
        return;

    compassRectDef_s rect;
    rect.x = bx;
    rect.y = by;
    rect.w = bw;
    rect.h = bh;
    rect.horzAlign = 5; // identity placement (FUN_822b36e8 case 5)
    rect.vertAlign = 5;

    compassRectDef_s scratch = {0.0f, 0.0f, 0.0f, 0.0f, 0, 0};

    int mode = compass_native_mode->current.integer;

    if (compass_native_bg != nullptr && compass_native_bg->current.enabled)
        DrawNativeSpecMap(mode, &scratch, &rect, rect.horzAlign, rect.vertAlign);

    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};

    if (caster_dots != nullptr && caster_dots->current.enabled)
    {
        DrawCasterDots(mode, &scratch, &rect, rect.horzAlign, rect.vertAlign);
    }
    else
    {
        // v54 fix: the original else-body was braceless; the swap
        // expansion needs its own scope.
        const float fs = static_cast<float>(
            (caster_arrow_friendly != nullptr) ? caster_arrow_friendly->current.integer : 32);
        const float ofw = ArrowSizePush(0, fs);
        const float ofh = ArrowSizePush(1, fs);
        CompassDrawActors_fn(0, mode, &scratch, &rect, color);
        ArrowSizePop(0, ofw);
        ArrowSizePop(1, ofh);
    }

    // v34: objective icons under the player blips.
    DrawObjectiveIcons(mode, &scratch, &rect, rect.horzAlign, rect.vertAlign);

    // v29: enemy team as red dots, composited over the native arrows.
    DrawEnemyDots(mode, &scratch, &rect, rect.horzAlign, rect.vertAlign);

}

// --- v67: class-menu faded row panels (stage 1) ------------------------------
// Native CHOOSE-TEAM look: each row is a gradient_fadein bar (opaque toward the
// text edge, fading off the other way), the selected row brighter, with a thin
// separator after a configurable row. GSC publishes the live state via dvars;
// geometry is GSC virtual 640x480 units scaled to full by scaleVirtualToFull.
//
// Stage 1 draws from OnCG_DrawActive, which runs AFTER the hud pass, so these
// land ON TOP of the GSC row text -- hence the deliberately low default alpha so
// the text still reads through. Stage 2 moves the draw behind the text by
// piggybacking the menu's background blit in the R_DrawStretchPic detour.
static int s_gradMat = 0;

static void DrawClassMenuPanels()
{
    if (classmenu_panels == nullptr || !classmenu_panels->current.enabled)
        return;

    if (s_gradMat == 0)
    {
        const int g = ResolveMaterialStrict("gradient_fadein");
        s_gradMat = (g != 0) ? g : s_whiteMat; // white fallback so the body still shows
    }
    if (s_whiteMat == 0)
        s_whiteMat = R_RegisterMaterial_fn(4, "white");
    if (s_gradMat == 0 || s_whiteMat == 0)
        return;

    // v68: geometry in per-mille of the real screen (0..1000), NOT 640x480
    // virtual. The GSC menu hud maps x at ~half scaleVirtualToFull[0], so a
    // shared virtual basis put the panels ~2x too wide / too far right. Screen
    // fractions decouple us from the GSC hud scale entirely -- we just dial the
    // panels onto wherever the GSC text lands.
    const float scrW = scrPlaceFullUnsafe.scaleVirtualToFull[0] * 640.0f;
    const float scrH = scrPlaceFullUnsafe.scaleVirtualToFull[1] * 480.0f;

    const float pxR   = ((classmenu_px    != nullptr) ? classmenu_px->current.integer    : 244) / 1000.0f * scrW; // right edge
    const float pw    = ((classmenu_pw    != nullptr) ? classmenu_pw->current.integer    : 175) / 1000.0f * scrW; // width
    const float pyT   = ((classmenu_py    != nullptr) ? classmenu_py->current.integer    : 360) / 1000.0f * scrH; // first row top
    const float pitch = ((classmenu_pitch != nullptr) ? classmenu_pitch->current.integer :  34) / 1000.0f * scrH;
    const float ph    = ((classmenu_ph    != nullptr) ? classmenu_ph->current.integer    :  28) / 1000.0f * scrH;

    int n = (classmenu_n != nullptr) ? classmenu_n->current.integer : 7;
    if (n < 1) n = 1;
    if (n > 16) n = 16;
    const int idx = (classmenu_idx != nullptr) ? classmenu_idx->current.integer : -1;
    const int sep = (classmenu_sep != nullptr) ? classmenu_sep->current.integer : 4;
    // v101: native-style group gap -- rows past the divider drop by sepGapPx so
    // the divider sits in an open gap (not pinched between two panels). One
    // 480-space value (classmenu_sepgap) drives panels (here), the (A) glyph,
    // and the GSC text so all three stay aligned.
    const float sepGap480 = (classmenu_sepgap != nullptr) ? (float)classmenu_sepgap->current.integer : 0.0f;
    const float sepGapPx  = (sep >= 0) ? (sepGap480 / 480.0f * scrH) : 0.0f;
    int solidPct = (classmenu_solid != nullptr) ? classmenu_solid->current.integer : 60;
    if (solidPct < 0) solidPct = 0; if (solidPct > 100) solidPct = 100;
    const bool flip = (classmenu_fade != nullptr) && classmenu_fade->current.enabled;
    const float a0 = ((classmenu_a0 != nullptr) ? classmenu_a0->current.integer : 45) / 100.0f;
    const float a1 = ((classmenu_a1 != nullptr) ? classmenu_a1->current.integer : 80) / 100.0f;

    const float solidW  = pw * (solidPct / 100.0f); // opaque body, right portion
    const float pxL     = pxR - pw;                 // panel left edge
    const float pxBody  = pxR - solidW;             // solid left edge = fade right edge
    // fade strip: transparent at far-left, opaque where it meets the solid body.
    const float s0 = flip ? 0.0f : 1.0f; // far-left sample
    const float s1 = flip ? 1.0f : 0.0f; // meets-the-body sample

    // v80: native row bars cut the TOP-RIGHT corner at the text (right) end and
    // fade out on the LEFT (far end) -- the mirror of the header's far-end cut.
    // The chamfer cap (button_highlight_end, the same donor native uses) sits on
    // the RIGHT so it caps the SOLID part of the bar (no floating tab on the
    // faded end); the body is pulled back by capW so the cap forms the chamfered
    // end, and the fade strip fills the whole left portion. classmenu_capright
    // toggles the side; caps/capt still orient which corner the chamfer cuts.
    const bool  capOn = (classmenu_cap == nullptr) || classmenu_cap->current.enabled;
    if (capOn && s_capMat == 0)
        s_capMat = ResolveMaterialStrict("button_highlight_end");
    const float capW  = (capOn && s_capMat != 0)
        ? (((classmenu_capw != nullptr) ? classmenu_capw->current.integer : 5) / 1000.0f * scrW) : 0.0f;
    const bool  capRight = (classmenu_capright == nullptr) || classmenu_capright->current.enabled;
    const bool  capSFlip = (classmenu_caps == nullptr) || classmenu_caps->current.enabled;
    const bool  capTFlip = (classmenu_capt != nullptr) && classmenu_capt->current.enabled;
    const float cs0 = capSFlip ? 1.0f : 0.0f, cs1 = capSFlip ? 0.0f : 1.0f;
    const float ct0 = capTFlip ? 1.0f : 0.0f, ct1 = capTFlip ? 0.0f : 1.0f;
    // x-layout depends on which end carries the cap.
    float capX, bodyX, bodyW, fadeX, fadeW;
    if (capRight)
    {
        capX  = pxR - capW;                 // cap at the right (text) end
        bodyX = pxBody;
        bodyW = (pxR - capW) - pxBody;       // body stops short for the cap
        fadeX = pxL;                         // fade fills the whole left portion
        fadeW = pxBody - pxL;
    }
    else
    {
        capX  = pxL;                         // legacy: cap at the left end
        bodyX = pxBody;
        bodyW = solidW;
        fadeX = pxL + capW;
        fadeW = pxBody - fadeX;
    }
    if (bodyW < 0.0f) bodyW = 0.0f;

    const float cr = ((classmenu_cr != nullptr) ? classmenu_cr->current.integer : 150) / 255.0f;
    const float cg = ((classmenu_cg != nullptr) ? classmenu_cg->current.integer : 165) / 255.0f;
    const float cb = ((classmenu_cb != nullptr) ? classmenu_cb->current.integer : 175) / 255.0f;
    float col[4] = {cr, cg, cb, 1.0f};
    const int skipIdx = (classmenu_skip != nullptr) ? classmenu_skip->current.integer : -1;
    for (int i = 0; i < n; ++i)
    {
        if (i == skipIdx)
            continue;   // v187: GSC spacer row -- pure gap, no panel
        const float topY = pyT + i * pitch + ((sep >= 0 && i > sep) ? sepGapPx : 0.0f);
        col[3] = (i == idx) ? a1 : a0;
        if (bodyW > 0.5f)
            R_DrawStretchPic_fn(bodyX, topY, bodyW, ph, 0.0f, 0.0f, 1.0f, 1.0f, col, s_whiteMat);
        if (fadeW > 0.5f)
            R_DrawStretchPic_fn(fadeX, topY, fadeW, ph, s0, 0.0f, s1, 1.0f, col, s_gradMat);
        if (capW > 0.5f)
            R_DrawStretchPic_fn(capX, topY, capW, ph, cs0, ct0, cs1, ct1, col, s_capMat);
    }

    if (sep >= 0 && sep < n - 1)
    {
        // v99: shorter than the rows and tucked under the chamfer, like native.
        // Right edge sits at the panel BODY edge (pxR - capW, where the chamfer
        // begins); width = classmenu_sepw pct of the row width, so it stops short
        // on the LEFT. Gradient fade s0->s1 (transparent left, opaque right),
        // flat edges. Thickness = classmenu_seph, alpha = classmenu_sepa, length
        // = classmenu_sepw -- all free GSC tweaks, no rebuild. The thin v98 bar
        // exposed the panel edges in the gap ("silver top/bottom"); a taller
        // classmenu_seph covers it. Default is SOLID opaque (sepfade 0); set
        // classmenu_sepfade 1 for the horizontal gradient fade instead.
        const int   sephPx  = (classmenu_seph != nullptr) ? classmenu_seph->current.integer : 2;
        const float midY    = pyT + sep * pitch + ph + ((pitch - ph) + sepGapPx) * 0.5f;
        const float sh      = (scrH / 480.0f) * static_cast<float>(sephPx);
        const float sepTopY = midY - sh * 0.5f;
        const float sepa    = ((classmenu_sepa != nullptr) ? classmenu_sepa->current.integer : 45) / 100.0f;
        const bool  sepFade = (classmenu_sepfade == nullptr) || classmenu_sepfade->current.enabled;
        float scol[4] = {cr, cg, cb, sepa};

        if (sepFade)
        {
            int sepwPct = (classmenu_sepw != nullptr) ? classmenu_sepw->current.integer : 70;
            if (sepwPct < 5) sepwPct = 5;
            if (sepwPct > 100) sepwPct = 100;
            const float sepRX = (capW > 0.5f) ? (pxR - capW) : pxR; // tuck under the chamfer
            const float sepW  = (sepRX - pxL) * (sepwPct / 100.0f); // span = tucked-right -> panel left
            const float sepLX = sepRX - sepW;                       // sepw 100 reaches the panel left edge
            R_DrawStretchPic_fn(sepLX, sepTopY, sepW, sh, s0, 0.0f, s1, 1.0f, scol, s_gradMat);
        }
        else
        {
            // v100: SOLID opaque bar -- same shorter + tucked shape as the fade
            // branch (right edge under the chamfer, length = classmenu_sepw), but
            // a flat white fill at FULL alpha. "No transparency". This is the
            // default. Thickness = classmenu_seph, length = classmenu_sepw, both
            // free GSC tweaks.
            int sepwPct = (classmenu_sepw != nullptr) ? classmenu_sepw->current.integer : 70;
            if (sepwPct < 5) sepwPct = 5;
            if (sepwPct > 100) sepwPct = 100;
            const float sepRX = (capW > 0.5f) ? (pxR - capW) : pxR; // tuck under the chamfer
            const float sepW  = (sepRX - pxL) * (sepwPct / 100.0f); // sepw 100 reaches the panel left edge
            const float sepLX = sepRX - sepW;
            float ocol[4] = {cr, cg, cb, 1.0f};                     // opaque, no fade
            R_DrawStretchPic_fn(sepLX, sepTopY, sepW, sh, 0.0f, 0.0f, 1.0f, 1.0f, ocol, s_whiteMat);
        }
    }
}

// --- v91: weapon-table chrome (cells + center glow + side shadow + frame) -----
// Drawn BEHIND the GSC weapon images/names by piggybacking the header-cap blit,
// same path as DrawClassMenuPanels. Per-mille screen geometry 0..1000, calibrated
// by eye to overlay the GSC table -- the GSC hud maps 640-space at a different
// scale, so we do NOT reuse ct_x/ct_w. Gated by classmenu_panels while the menu
// is open. All tunable via ctbl_* so the look is dialed without a rebuild.
static int s_ctShadMat = 0;

static void DrawClassTable()
{
    if (ctbl_on != nullptr && !ctbl_on->current.enabled)
        return;
    if (classmenu_panels == nullptr || !classmenu_panels->current.enabled)
        return;

    if (s_whiteMat == 0)
        s_whiteMat = R_RegisterMaterial_fn(4, "white");
    if (s_ctShadMat == 0)
    {
        const int g = ResolveMaterialStrict("gradient_fadein");
        s_ctShadMat = (g != 0) ? g : s_whiteMat;
    }
    if (s_whiteMat == 0)
        return;

    const float scrW = scrPlaceFullUnsafe.scaleVirtualToFull[0] * 640.0f;
    const float scrH = scrPlaceFullUnsafe.scaleVirtualToFull[1] * 480.0f;

    const float pxR = ((ctbl_px  != nullptr) ? ctbl_px->current.integer  : 918) / 1000.0f * scrW;
    const float pw  = ((ctbl_pw  != nullptr) ? ctbl_pw->current.integer  : 290) / 1000.0f * scrW;
    const float py  = ((ctbl_py  != nullptr) ? ctbl_py->current.integer  : 190) / 1000.0f * scrH;
    const float ph  = ((ctbl_ph  != nullptr) ? ctbl_ph->current.integer  : 200) / 1000.0f * scrH;
    const float gap = ((ctbl_gap != nullptr) ? ctbl_gap->current.integer :  12) / 1000.0f * scrH;
    const float gh  = ((ctbl_gh  != nullptr) ? ctbl_gh->current.integer  :  90) / 1000.0f * scrH;

    const float pxL = pxR - pw;
    const float y2  = py + ph + gap;
    const float gy  = y2 + ph + gap;

    // v94: camo over the primary cell, TILED (no stretch). GSC publishes the
    // material name in ct_camo ("" = none/grey). Drawn here -> behind the GSC
    // weapon image (a sort-1 hudelem) and from the DLL budget, so it shows in
    // strat, unlike the old GSC ct_p_camo hudelem the per-client pool shed.
    {
        const char *camoName = Dvar_GetString("ct_camo");
        if (camoName != nullptr && camoName[0] != '\0')
        {
            const int camoMat = ResolveMaterialStrict(camoName);
            if (camoMat != 0)
            {
                const float camoA =
                    ((ct_camo_a != nullptr) ? ct_camo_a->current.integer : 85) / 100.0f;
                float ccol[4] = {1.0f, 1.0f, 1.0f, camoA};
                const float cellX = pxL, cellY = py, cellW = pw, cellH = ph;
                // square tiles sized to the cell height -> no vertical stretch,
                // repeated across the wide cell; edge tile cropped via UV.
                float tile = cellH *
                    (((ct_camo_tile != nullptr) ? ct_camo_tile->current.integer : 100) / 100.0f);
                if (tile < 4.0f) tile = cellH;
                float tx = cellX;
                while (tx < cellX + cellW - 0.5f)
                {
                    float tw = tile, s1 = 1.0f;
                    if (tx + tw > cellX + cellW)
                    {
                        tw = (cellX + cellW) - tx;
                        s1 = tw / tile; // partial edge tile: crop the texture
                    }
                    R_DrawStretchPic_fn(tx, cellY, tw, cellH, 0.0f, 0.0f, s1, 1.0f, ccol, camoMat);
                    tx += tile;
                }
            }
        }
    }

    // gradient_fadein samples 0 = transparent, 1 = opaque (corrected; the old
    // DrawClassMenuPanels comment had it inverted). ctbl_flip swaps every
    // gradient direction together (glow + side shadows) if it still reads wrong
    // on box, so the polarity is a free GSC dvar, not a rebuild.
    const bool ctblFlip = (ctbl_flip != nullptr) && ctbl_flip->current.enabled;

    // 4 separator-bar centers: table top, primary-secondary, secondary-grenade, bottom
    const float barY[4] = {
        py - gap * 0.5f,
        py + ph + gap * 0.5f,
        y2 + ph + gap * 0.5f,
        gy + gh + gap * 0.5f
    };

    // ctbl_ca = bar thickness (480-space px); glowa = center-glow alpha;
    // framea = faint flat base-line alpha; gapa = grey gap-fill alpha;
    // shada = side drop-shadow alpha.
    const int   barhPx = (ctbl_ca     != nullptr) ? ctbl_ca->current.integer     : 4;
    const float glowa  = ((ctbl_glowa  != nullptr) ? ctbl_glowa->current.integer  : 80) / 100.0f;
    const float basea  = ((ctbl_framea != nullptr) ? ctbl_framea->current.integer : 30) / 100.0f;
    const float gapa   = ((ctbl_gapa   != nullptr) ? ctbl_gapa->current.integer   : 35) / 100.0f;
    const float shada  = ((ctbl_shada  != nullptr) ? ctbl_shada->current.integer  : 45) / 100.0f;
    const float barH  = (scrH / 480.0f) * static_cast<float>(barhPx);
    const float halfW = pw * 0.5f;

    // v93: fill the two interior gap bands (under primary, under secondary) so
    // the black background no longer shows between the GSC grey cells. Height =
    // gap (tracks the geometry dvars). Drawn behind the GSC weapon images (this
    // runs on the header-cap blit piggyback, before the images), so even a
    // slightly mis-seated fill can never cover a gun -- the image paints on top.
    if (gapa > 0.01f && pw > 1.0f)
    {
        float gf[4] = { 0.62f, 0.64f, 0.70f, gapa };
        R_DrawStretchPic_fn(pxL, py + ph, pw, gap, 0.0f, 0.0f, 1.0f, 1.0f, gf, s_whiteMat);
        R_DrawStretchPic_fn(pxL, y2 + ph, pw, gap, 0.0f, 0.0f, 1.0f, 1.0f, gf, s_whiteMat);
    }

    // v93: side drop-shadows down the left/right table edges. Each strip is
    // opaque at the OUTER edge of the table and fades inward, so the table reads
    // as lifted off the background. Black, gradient_fadein. Drawn before the
    // bars so the silver glow stays crisp on top.
    if (shada > 0.01f && pw > 1.0f)
    {
        const float shadW   = pw * 0.16f;
        const float shadTop = py - gap * 0.5f;
        const float shadH   = (gy + gh + gap * 0.5f) - shadTop;
        const float sOuter  = ctblFlip ? 0.0f : 1.0f; // table outer edge: opaque
        const float sInner  = ctblFlip ? 1.0f : 0.0f; // toward center: transparent
        float sh[4] = { 0.0f, 0.0f, 0.0f, shada };
        R_DrawStretchPic_fn(pxL,         shadTop, shadW, shadH, sOuter, 0.0f, sInner, 1.0f, sh, s_ctShadMat);
        R_DrawStretchPic_fn(pxR - shadW, shadTop, shadW, shadH, sInner, 0.0f, sOuter, 1.0f, sh, s_ctShadMat);
    }

    for (int i = 0; i < 4; ++i)
    {
        const float by = barY[i] - barH * 0.5f;

        // faint flat base line for definition
        if (basea > 0.01f && barH > 0.5f)
        {
            float base[4] = { 0.72f, 0.74f, 0.80f, basea };
            R_DrawStretchPic_fn(pxL, by, pw, barH, 0.0f, 0.0f, 1.0f, 1.0f, base, s_whiteMat);
        }

        // silver center glow: two gradient_fadein halves, transparent at the bar
        // ends and opaque-bright where they meet at the center. 0=transparent,
        // 1=opaque, so the inner sample is 1; ctbl_flip swaps if inverted.
        if (glowa > 0.01f && barH > 0.5f)
        {
            const float gOuter = ctblFlip ? 1.0f : 0.0f; // bar ends
            const float gInner = ctblFlip ? 0.0f : 1.0f; // bar center
            float gl[4] = { 0.95f, 0.97f, 1.0f, glowa };
            R_DrawStretchPic_fn(pxL,         by, halfW, barH, gOuter, 0.0f, gInner, 1.0f, gl, s_ctShadMat);
            R_DrawStretchPic_fn(pxL + halfW, by, halfW, barH, gInner, 0.0f, gOuter, 1.0f, gl, s_ctShadMat);
        }
    }
}

// --- v81: native select-button glyph via the DLL text path -------------------
static Font_s *s_glyphFont = nullptr;
static int s_glyphFontIdx = -1;
static const char *s_selGlyphStr = nullptr;

static void DrawClassMenuSelGlyph()
{
    if (classmenu_glyph == nullptr || !classmenu_glyph->current.enabled)
        return;
    if (classmenu_panels == nullptr || !classmenu_panels->current.enabled)
        return; // only while the GSC class menu is open

    // Resolve the native localized glyph string once. Localized-string pointer
    // (process-stable), so NOT flushed by the v46 4s material tick.
    if (s_selGlyphStr == nullptr)
    {
        char ref[] = "PLATFORM_UI_SELECTBUTTON";
        s_selGlyphStr = UI_SafeTranslateString(ref);
    }
    const char *g = (s_selGlyphStr != nullptr) ? s_selGlyphStr : "";

    int fidx = (classmenu_glyph_font != nullptr) ? classmenu_glyph_font->current.integer : 5;
    if (fidx < 0 || fidx > 6)
        fidx = 5;
    if (s_glyphFont == nullptr || fidx != s_glyphFontIdx)
    {
        s_glyphFont = R_RegisterFont(kCasterFonts[fidx]);
        if (s_glyphFont == nullptr)
            s_glyphFont = R_RegisterFont("fonts/consoleFont");
        s_glyphFontIdx = fidx;
    }
    if (s_glyphFont == nullptr)
        return;

    const float x  = static_cast<float>((classmenu_glyph_x  != nullptr) ? classmenu_glyph_x->current.integer  : 360);
    const float y0 = static_cast<float>((classmenu_glyph_y  != nullptr) ? classmenu_glyph_y->current.integer  : 300);
    const float dy = static_cast<float>((classmenu_glyph_dy != nullptr) ? classmenu_glyph_dy->current.integer : 30);
    const float sc = static_cast<float>(
        (classmenu_glyph_scale != nullptr) ? classmenu_glyph_scale->current.integer : 100) / 100.0f;
    const int idx = (classmenu_idx != nullptr) ? classmenu_idx->current.integer : -1;
    // v101: match the panel/text group gap so the (A) tracks the selected row
    // once it drops below the divider.
    const int   gsep = (classmenu_sep    != nullptr) ? classmenu_sep->current.integer            : -1;
    const float ggap = (classmenu_sepgap != nullptr) ? (float)classmenu_sepgap->current.integer  : 0.0f;

    static const float col[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    if (idx >= 0)
    {
        const float y = y0 + static_cast<float>(idx) * dy
                        + ((gsep >= 0 && idx > gsep) ? ggap : 0.0f);
        R_AddCmdDrawText(g, 32, s_glyphFont, x, y, sc, sc, 0.0f, col, 0);
    }

    // Diagnostic: dump the resolved glyph string bytes as hex, so we see what
    // it actually is and whether it is non-empty in the dead state.
    if (classmenu_glyph_dump != nullptr && classmenu_glyph_dump->current.enabled)
    {
        char info[160];
        static const char hexd[] = "0123456789ABCDEF";
        int o = 0;
        const char *pre = "SELGLYPH len=";
        for (int i = 0; pre[i] != '\0'; ++i)
            info[o++] = pre[i];
        int n = 0;
        while (g[n] != '\0' && n < 16)
            ++n;
        if (n >= 10)
        {
            info[o++] = static_cast<char>('0' + n / 10);
            info[o++] = static_cast<char>('0' + n % 10);
        }
        else
        {
            info[o++] = static_cast<char>('0' + n);
        }
        info[o++] = ' ';
        info[o++] = ':';
        for (int i = 0; i < n; ++i)
        {
            const unsigned char c = static_cast<unsigned char>(g[i]);
            info[o++] = ' ';
            info[o++] = hexd[(c >> 4) & 0xF];
            info[o++] = hexd[c & 0xF];
        }
        info[o] = '\0';
        static Font_s *dumpFont = R_RegisterFont("fonts/consoleFont");
        static const float dcol[4] = {1.0f, 1.0f, 0.3f, 1.0f};
        R_AddCmdDrawText(info, 160, dumpFont, 10.f, 190.f, 1.0f, 1.0f, 0.0f, dcol, 0);
    }
}

// --- v90: class-table weapon names via the DLL text path ---------------------
// GSC publishes ct_pname / ct_sname (weapon labels) while the loadout table is
// shown; empty = do not draw. Command-add text (R_AddCmdDrawText), exactly like
// the caster stats and the (A) glyph, so it costs ZERO script font-string slots
// -- the table names no longer compete with the class-tree rows for the ~12
// per-client GSC text pool. Positions are dvars (text space); tune by screenshot
// like the (A) glyph. Gated on classmenu_panels (GSC class menu open).
static Font_s *s_ctNameFont = nullptr;
static int s_ctNameFontIdx = -1;

static void DrawClassTableNames()
{
    if (classmenu_panels == nullptr || !classmenu_panels->current.enabled)
        return; // only while the GSC class menu is open

    const char *pn = Dvar_GetString("ct_pname");
    const char *sn = Dvar_GetString("ct_sname");
    const bool havePn = (pn != nullptr && pn[0] != '\0');
    const bool haveSn = (sn != nullptr && sn[0] != '\0');
    if (!havePn && !haveSn)
        return;

    int fidx = (ct_name_font != nullptr) ? ct_name_font->current.integer : 4;
    if (fidx < 0 || fidx > 6)
        fidx = 4;
    if (s_ctNameFont == nullptr || fidx != s_ctNameFontIdx)
    {
        s_ctNameFont = R_RegisterFont(kCasterFonts[fidx]);
        if (s_ctNameFont == nullptr)
            s_ctNameFont = R_RegisterFont("fonts/consoleFont");
        s_ctNameFontIdx = fidx;
    }
    if (s_ctNameFont == nullptr)
        return;

    const float x  = static_cast<float>((ct_name_x  != nullptr) ? ct_name_x->current.integer  : 620);
    const float py = static_cast<float>((ct_name_py != nullptr) ? ct_name_py->current.integer : 265);
    const float sy = static_cast<float>((ct_name_sy != nullptr) ? ct_name_sy->current.integer : 476);
    const float sc = static_cast<float>(
        (ct_name_scale != nullptr) ? ct_name_scale->current.integer : 110) / 100.0f;

    // gold, matching the GSC name color (0.78, 0.66, 0.40)
    static const float col[4] = {0.78f, 0.66f, 0.40f, 1.0f};

    if (havePn)
        R_AddCmdDrawText(pn, 64, s_ctNameFont, x, py, sc, sc, 0.0f, col, 0);
    if (haveSn)
        R_AddCmdDrawText(sn, 64, s_ctNameFont, x, sy, sc, sc, 0.0f, col, 0);
}

// --- v24: R_DrawStretchPic detour -- the spec 2D-pass execution point --------
//
// Detour safety verified in Ghidra: 0x8216BAE8 opens
//     mfspr r12,LR / stw r12,-8(r1) / std r30,-0x18(r1) / std r31,-0x10(r1)
// -- four position-independent, branch-free instructions, which is exactly the
// 16-byte window codxe's Detour relocates (WriteFarBranch = 4 instructions).
// The `bl __savefpr` sits at instruction 6, outside the window, so the
// mis-relocation freeze (early-`bl` prologues) does not apply here.
//
// Trigger: the GSC caster map hudelem (scMap, material compass_map_<mapname>)
// renders through this function in plain follow-spectate. When we see that
// exact material blit and compass_native is on, the caster map was JUST drawn
// at the right place, in the right pass -- so we composite the native actor
// blips immediately after it. By construction this can never draw in the main
// menu (no scMap there), during gameplay (shoutcaster auto-off destroys
// scMap), or for playing clients (spectator-team hudelem).
//
// s_inNativeBlit guards re-entrancy: the blip drawer itself submits pics
// through this same function.

// ============================================================================
// [xenon] SPECTATOR KILLFEED TEAM COLORS. R_AddCmdDrawText detour: while the
// host spectates (kf_spec 1, published by GSC bw_kf_dll_publisher in
// maps/mp/bots/_menu.gsc), any drawn string exactly matching a roster name
// (kf_names1/2, ";"-joined) is recolored with the attack/defense palette
// (kf_col1/2, "r g b"). Original alpha is preserved so the killfeed fade-out
// still works. Rosters are cached and re-split only when the dvar string
// actually changes. Everything short-circuits on kf_spec != 1, so gameplay
// rendering is untouched. NOTE: this file's own R_AddCmdDrawText calls (stat
// columns, caster table) route through the hook after install -- safe, they
// only recolor on exact roster-name matches while spectating.
// ============================================================================
Detour R_AddCmdDrawText_Detour;

#define XN_KF_MAX_NAMES 18
#define XN_KF_NAME_LEN 40

struct XnKfRoster
{
    char raw[512];
    char names[XN_KF_MAX_NAMES][XN_KF_NAME_LEN];
    int count;
};
static XnKfRoster s_kfRoster[2];

static void XN_KF_UpdateRoster(int idx, const char *raw)
{
    XnKfRoster &r = s_kfRoster[idx];
    if (raw == nullptr)
        raw = "";
    if (strncmp(r.raw, raw, sizeof(r.raw) - 1) == 0)
        return;
    strncpy(r.raw, raw, sizeof(r.raw) - 1);
    r.raw[sizeof(r.raw) - 1] = '\0';

    r.count = 0;
    const char *p = r.raw;
    while (*p && r.count < XN_KF_MAX_NAMES)
    {
        const char *sep = strchr(p, ';');
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        if (len > 0 && len < XN_KF_NAME_LEN)
        {
            memcpy(r.names[r.count], p, len);
            r.names[r.count][len] = '\0';
            r.count++;
        }
        if (!sep)
            break;
        p = sep + 1;
    }
}

static int XN_KF_DvarInt(const char *name, int def)
{
    const char *v = Dvar_GetString(name);
    if (v == nullptr || v[0] == '\0')
        return def;
    return atoi(v);
}

// 0 = no match, 1 = attack, 2 = defense.
// v3 matcher: the killfeed can compose a name into a longer run (icon glyph
// codes / color codes follow it), so inside the killfeed REGION a prefix
// match is accepted when the name boundary is a terminator, a clip point, a
// space, a ^ code, or a control glyph. The region fence (see the hook) keeps
// this loose rule away from the scoreboard and other UI text.
static int XN_KF_MatchName(const char *text, int maxChars)
{
    while (text[0] == '^' && text[1] >= '0' && text[1] <= '9')
        text += 2;

    for (int t = 0; t < 2; ++t)
    {
        for (int i = 0; i < s_kfRoster[t].count; ++i)
        {
            const char *nm = s_kfRoster[t].names[i];
            const size_t len = strlen(nm);
            if (len == 0)
                continue;
            if (strncmp(text, nm, len) != 0)
                continue;
            const char nxt = text[len];
            if (nxt == '\0' || (maxChars > 0 && (size_t)maxChars == len)
                || nxt == ' ' || nxt == '^' || (unsigned char)nxt < 0x20)
                return t + 1;
        }
    }
    return 0;
}

static void XN_KF_ParseColor(const char *str, float *out)
{
    out[0] = out[1] = out[2] = 1.0f;
    if (str != nullptr)
        sscanf(str, "%f %f %f", &out[0], &out[1], &out[2]);
}

typedef void (*R_AddCmdDrawText_t)(const char *, int, Font_s *, double, double, double, double, double,
                                   const float *, int);

void R_AddCmdDrawText_Hook(const char *text, int maxChars, Font_s *font, double x, double y, double xScale,
                           double yScale, double rotation, const float *color, int style)
{
    if (text != nullptr)
    {
        const char *spec = Dvar_GetString("kf_spec");
        if (spec != nullptr && spec[0] == '1')
        {
            // REGION FENCE (v3): only recolor inside the killfeed band --
            // without it the scoreboard name column (also drawn through this
            // function) picked up team colors; that font must stay white.
            // Killfeed is LEFT-anchored in the ~1024x768 draw space. Fence
            // edges are dvar-tunable live (no rebuild): kf_x1 / kf_y0 / kf_y1.
            const int fenceX1 = XN_KF_DvarInt("kf_x1", 420);
            const int fenceY0 = XN_KF_DvarInt("kf_y0", 0);
            const int fenceY1 = XN_KF_DvarInt("kf_y1", 768);
            const bool inFence = (x < (double)fenceX1 && y >= (double)fenceY0 && y <= (double)fenceY1);

            // [diag] set kf_debug 1 -> dump every text draw while spectating
            // (throttled to unique consecutive strings) into the debug log so
            // the exact killfeed string/coords shape is visible in xenia.log.
            const char *kfdbg = Dvar_GetString("kf_debug");
            if (kfdbg != nullptr && kfdbg[0] == '1')
            {
                static char s_lastDump[64];
                if (strncmp(s_lastDump, text, sizeof(s_lastDump) - 1) != 0)
                {
                    strncpy(s_lastDump, text, sizeof(s_lastDump) - 1);
                    s_lastDump[sizeof(s_lastDump) - 1] = '\0';
                    DbgPrint("[kfdbg] max=%d x=%.0f y=%.0f fence=%d [%s]\n", maxChars, (float)x, (float)y,
                             inFence ? 1 : 0, text);
                }
            }

            XN_KF_UpdateRoster(0, Dvar_GetString("kf_names1"));
            XN_KF_UpdateRoster(1, Dvar_GetString("kf_names2"));

            const int team = inFence ? XN_KF_MatchName(text, maxChars) : 0;
            if (team != 0)
            {
                float col[4];
                XN_KF_ParseColor(Dvar_GetString(team == 1 ? "kf_col1" : "kf_col2"), col);
                col[3] = (color != nullptr) ? color[3] : 1.0f; // keep the fade
                R_AddCmdDrawText_Detour.GetOriginal<R_AddCmdDrawText_t>()(text, maxChars, font, x, y, xScale,
                                                                          yScale, rotation, col, style);
                return;
            }
        }
    }

    R_AddCmdDrawText_Detour.GetOriginal<R_AddCmdDrawText_t>()(text, maxChars, font, x, y, xScale, yScale,
                                                              rotation, color, style);
}

// [xenon] Killfeed recolor, second net: SCR_DrawSmallStringExt (0x822C9B88).
// The R_AddCmdDrawText detour colored the scoreboard while spectating but the
// killfeed stayed white -> the feed's name text draws through another path.
// Same gates as the primary hook: kf_spec, region fence, exact roster match.
// Debug tag [kfdbg2] under the same kf_debug 1 switch.
Detour SCR_DrawSmallStringExt_Detour;

typedef void (*SCR_DrawSmallStringExt_t)(unsigned int, unsigned int, const char *, const float *);

void SCR_DrawSmallStringExt_Hook(unsigned int x, unsigned int y, const char *string, const float *setColor)
{
    if (string != nullptr)
    {
        const char *spec = Dvar_GetString("kf_spec");
        if (spec != nullptr && spec[0] == '1')
        {
            const int fenceX1 = XN_KF_DvarInt("kf_x1", 100);
            const int fenceY0 = XN_KF_DvarInt("kf_y0", 0);
            const int fenceY1 = XN_KF_DvarInt("kf_y1", 768);
            const bool inFence = ((int)x < fenceX1 && (int)y >= fenceY0 && (int)y <= fenceY1);

            const char *kfdbg = Dvar_GetString("kf_debug");
            if (kfdbg != nullptr && kfdbg[0] == '1')
            {
                static char s_lastDump2[64];
                if (strncmp(s_lastDump2, string, sizeof(s_lastDump2) - 1) != 0)
                {
                    strncpy(s_lastDump2, string, sizeof(s_lastDump2) - 1);
                    s_lastDump2[sizeof(s_lastDump2) - 1] = '\0';
                    DbgPrint("[kfdbg2] x=%u y=%u fence=%d [%s]\n", x, y, inFence ? 1 : 0, string);
                }
            }

            XN_KF_UpdateRoster(0, Dvar_GetString("kf_names1"));
            XN_KF_UpdateRoster(1, Dvar_GetString("kf_names2"));
            const int team = inFence ? XN_KF_MatchName(string, 0) : 0;
            if (team != 0)
            {
                float col[4];
                XN_KF_ParseColor(Dvar_GetString(team == 1 ? "kf_col1" : "kf_col2"), col);
                col[3] = (setColor != nullptr) ? setColor[3] : 1.0f;
                SCR_DrawSmallStringExt_Detour.GetOriginal<SCR_DrawSmallStringExt_t>()(x, y, string, col);
                return;
            }
        }
    }

    SCR_DrawSmallStringExt_Detour.GetOriginal<SCR_DrawSmallStringExt_t>()(x, y, string, setColor);
}

// ============================================================================
// [xenon] Killfeed recolor, THIRD net -- the hudelem/UI effects-text pipeline.
// kf_debug proved the killfeed text never passes 0x8216C0B8 (plain) nor
// 0x822C9B88 (small string). Ghidra (TU4): the UI text wrapper 0x821EB218
// submits through 0x8216BDA8 (DrawTextWithEffects: ...color, style, glow
// color, fx materials, decay params) or 0x8216BF28 (glow-flag variant). Both
// share 0x8216C0B8's slot layout for the first 10 args (color = stack slot 9
// at 0x54, style = slot 10 at 0x5C; slots are 8 bytes), then up to 7 effect
// slots (0x64..0x94) -- the hooks declare and forward ALL 17 slots verbatim,
// only swapping the color pointer on an exact roster-name match while the
// host spectates. No region fence here: this pipeline draws killfeed lines
// and overhead nametags (team-coloring nametags in spec view is consistent),
// while scoreboard/caster text lives on the plain pipeline.
// ============================================================================
// Corrected signatures from Ghidra (TU4). CORE (proven by the working
// R_AddCmdDrawText hook): 3 int/ptr slots (text, maxChars, font) + 5 doubles
// (x, y, xScale, yScale, rotation), after which stack args pack from 0x54:
//   FxB 0x8216BF28: color(0x54) style(0x5c) glow(0x64) glowFlag-int(0x6c)
//   FxA 0x8216BDA8: color(0x54) style(0x5c) glow(0x64) then SIX ints
//     (0x6c/0x74/0x7c/0x84/0x8c/0x94) -- fx material indices + decay. The
//     0x8216BDA8 body DEREFERENCES 0x6c/0x74/0x7c as material pointers when
//     they are nonzero, so ALL SIX must be forwarded verbatim as ints (my
//     first attempt froze because it typed two of them as void* and shared a
//     single 17-arg typedef across both variants -> bf28 got fed garbage in
//     the extra slots).
typedef void (*R_AddCmdDrawTextFxA_t)(const char *, int, void *, double, double, double, double, double,
                                      const float *, int, const float *, int, int, int, int, int, int);
typedef void (*R_AddCmdDrawTextFxB_t)(const char *, int, void *, double, double, double, double, double,
                                      const float *, int, const float *, int);

Detour R_AddCmdDrawTextFxA_Detour; // 0x8216BDA8 -- lazily armed (kf_fx_hook 1)
Detour R_AddCmdDrawTextFxB_Detour; // 0x8216BF28 -- lazily armed (kf_fx_hook 1)

static const float *XN_KF_FilterColor(const char *text, const float *color, float *scratch, const char *dbgTag)
{
    if (text == nullptr)
        return color;
    const char *spec = Dvar_GetString("kf_spec");
    if (spec == nullptr || spec[0] != '1')
        return color;

    const char *kfdbg = Dvar_GetString("kf_debug");
    if (kfdbg != nullptr && kfdbg[0] == '1')
    {
        static char s_lastDumpFx[64];
        if (strncmp(s_lastDumpFx, text, sizeof(s_lastDumpFx) - 1) != 0)
        {
            strncpy(s_lastDumpFx, text, sizeof(s_lastDumpFx) - 1);
            s_lastDumpFx[sizeof(s_lastDumpFx) - 1] = '\0';
            DbgPrint("[%s] [%s]\n", dbgTag, text);
        }
    }

    XN_KF_UpdateRoster(0, Dvar_GetString("kf_names1"));
    XN_KF_UpdateRoster(1, Dvar_GetString("kf_names2"));
    const int team = XN_KF_MatchName(text, 0);
    if (team == 0)
        return color;
    XN_KF_ParseColor(Dvar_GetString(team == 1 ? "kf_col1" : "kf_col2"), scratch);
    scratch[3] = (color != nullptr) ? color[3] : 1.0f; // keep the fade
    return scratch;
}

void R_AddCmdDrawTextFxA_Hook(const char *text, int maxChars, void *font, double x, double y, double xs,
                              double ys, double rot, const float *color, int style, const float *glow,
                              int p6c, int p74, int p7c, int p84, int p8c, int p94)
{
    float scratch[4];
    color = XN_KF_FilterColor(text, color, scratch, "kfdbg3");
    R_AddCmdDrawTextFxA_Detour.GetOriginal<R_AddCmdDrawTextFxA_t>()(text, maxChars, font, x, y, xs, ys, rot,
                                                                    color, style, glow, p6c, p74, p7c, p84,
                                                                    p8c, p94);
}

void R_AddCmdDrawTextFxB_Hook(const char *text, int maxChars, void *font, double x, double y, double xs,
                              double ys, double rot, const float *color, int style, const float *glow,
                              int glowFlag)
{
    float scratch[4];
    color = XN_KF_FilterColor(text, color, scratch, "kfdbg4");
    R_AddCmdDrawTextFxB_Detour.GetOriginal<R_AddCmdDrawTextFxB_t>()(text, maxChars, font, x, y, xs, ys, rot,
                                                                    color, style, glow, glowFlag);
}

// Lazy arm: install the fx detours ONCE, only when kf_fx_hook flips to 1
// (default off = boot is always stable). Called every frame from
// OnCG_DrawActive. If the arg mapping is still wrong the freeze happens only
// when the USER deliberately sets kf_fx_hook 1 during a test; clearing it +
// reboot returns to a clean build (the dvar is not persisted).
static void XN_KF_LazyArmFxHooks()
{
    static bool s_armed = false;
    if (s_armed)
        return;
    const char *v = Dvar_GetString("kf_fx_hook");
    if (v == nullptr || v[0] != '1')
        return;
    s_armed = true;
    R_AddCmdDrawTextFxA_Detour = Detour(reinterpret_cast<void *>(0x8216BDA8u),
                                        reinterpret_cast<const void *>(R_AddCmdDrawTextFxA_Hook));
    R_AddCmdDrawTextFxA_Detour.Install();
    R_AddCmdDrawTextFxB_Detour = Detour(reinterpret_cast<void *>(0x8216BF28u),
                                        reinterpret_cast<const void *>(R_AddCmdDrawTextFxB_Hook));
    R_AddCmdDrawTextFxB_Detour.Install();
    DbgPrint("[kf] fx hooks ARMED (kf_fx_hook 1)\n");
}

// ============================================================================
// [xenon] SPECTATOR KILLFEED COLORS -- the REAL mechanism (Ghidra TU4).
// The obituary builder 0x822E4DB8 composes each killfeed line as a color-coded
// string "^<colorA><nameA> <icon> ^<colorB><nameB>". The per-name color-code
// CHARS arrive as register args (r5 = colorA, r7 = colorB); for a spectator
// they default to '7' (white) -- which is exactly the white feed. This hook
// remaps those two chars to the team codes (GSC kf_code1 attack / kf_code2
// defense) when the host spectates. Register-arg only, no stack pointers / fx
// materials -> the layout that the working R_AddCmdDrawText hook uses, so low
// freeze risk. Signature verified against the disassembly:
//   r3 ctx, r4 nameA, r5 colorA, r6 nameB, r7 colorB, r8 icon, f1/f2 doubles,
//   + one stack int (byte at 0x57).
typedef void (*BuildObituary_t)(void *, const char *, int, const char *, int, int, double, double, int);
Detour BuildObituary_Detour; // 0x822E4DB8 -- lazily armed (kf_obit 1)

static int XN_KF_CodeChar(int team, int fallback)
{
    const char *code = Dvar_GetString(team == 1 ? "kf_code1" : "kf_code2");
    if (code != nullptr && code[0] >= '0' && code[0] <= '9')
        return (int)code[0];
    return fallback;
}

void BuildObituary_Hook(void *ctx, const char *nameA, int colorA, const char *nameB, int colorB, int icon,
                        double x, double y, int flag9)
{
    const char *spec = Dvar_GetString("kf_spec");
    if (spec != nullptr && spec[0] == '1')
    {
        XN_KF_UpdateRoster(0, Dvar_GetString("kf_names1"));
        XN_KF_UpdateRoster(1, Dvar_GetString("kf_names2"));
        if (nameA != nullptr)
        {
            const int ta = XN_KF_MatchName(nameA, 0);
            if (ta != 0)
                colorA = XN_KF_CodeChar(ta, colorA);
        }
        if (nameB != nullptr)
        {
            const int tb = XN_KF_MatchName(nameB, 0);
            if (tb != 0)
                colorB = XN_KF_CodeChar(tb, colorB);
        }
    }
    BuildObituary_Detour.GetOriginal<BuildObituary_t>()(ctx, nameA, colorA, nameB, colorB, icon, x, y, flag9);
}

static void XN_KF_LazyArmObituary()
{
    static bool s_armed = false;
    if (s_armed)
        return;
    const char *v = Dvar_GetString("kf_obit");
    if (v == nullptr || v[0] != '1')
        return;
    s_armed = true;
    BuildObituary_Detour = Detour(reinterpret_cast<void *>(0x822E4DB8u),
                                  reinterpret_cast<const void *>(BuildObituary_Hook));
    BuildObituary_Detour.Install();
    DbgPrint("[kf] obituary hook ARMED (kf_obit 1)\n");
}

Detour R_DrawStretchPic_Detour;
static bool s_inNativeBlit = false;

// v122 diag capture ring: compass_map blit rects seen this frame. Written by
// R_DrawStretchPic_Hook below, printed + reset by DrawSpecCompassDiag (defined
// after the hook, runs in the DrawActive pass).
static float s_specBlitRects[8][4];
static int s_specBlitCount = 0;

void R_DrawStretchPic_Hook(float x, float y, float w, float h, float s0, float t0, float s1, float t1,
                           const float *color, int material)
{
    // v122: compass_map blit rect capture (read-only diagnostic). While
    // cg_speccompass_diag is set, record the rect of every blit that uses the
    // compass_map_<mapname> material this frame; DrawSpecCompassDiag (DrawActive
    // pass, runs after the HUD pass) prints and resets them. Purpose: measure
    // the ENGINE spectator full-map rect vs the GSC scMap rect so the v123
    // material swallow can discriminate them. No engine state is written.
    // (v121 wrote cg+0x4e508 = 1 here -- the KILLCAM flag; forced killcam
    // presentation; RETIRED, see the compass_spec_hide declaration comment.)
    if (cg_speccompass_diag != nullptr && cg_speccompass_diag->current.enabled)
    {
        const int diagHandle = RegisterCompassMapMaterial();
        if (diagHandle != 0 && material == diagHandle && s_specBlitCount < 8)
        {
            s_specBlitRects[s_specBlitCount][0] = x;
            s_specBlitRects[s_specBlitCount][1] = y;
            s_specBlitRects[s_specBlitCount][2] = w;
            s_specBlitRects[s_specBlitCount][3] = h;
            ++s_specBlitCount;
        }
    }

    // v65: class-menu cap chamfer V-flip. The GSC highlight/header/back caps
    // use button_highlight_end with the chamfer on the texture's TOP edge;
    // native X360 menus put it on the BOTTOM edge. GSC setshader cannot flip a
    // hud shader (negative dims ignored on the hudelem path -- RETIRED), but
    // every GSC hudelem shader blit reaches THIS function and it carries
    // explicit texcoords. So when GSC says the class menu is open
    // (menu_capflip) and the blit is the cap material, swap the two t values
    // (t0<->t1) to mirror the texture vertically. s0/s1 untouched -> chamfer
    // stays on the RIGHT, only moves top->bottom. Body rects use "white"
    // (different material) and pass through unchanged.
    //
    // v66: only flip the SLIM/TALL caps (header 10x38, selection 8x26). The
    // bottom Back-bar cap is WIDE (76x58) and flipping it inverted the bottom
    // panel; excluding it (h > w*1.5 is false for the wide cap) leaves it in
    // its original orientation. The test is scale-invariant -- the slim caps
    // stay h/w ~3+ and the back cap stays h/w ~0.76 after any aspect scaling,
    // so the 1.5 threshold sits safely in the gap.
    if (!s_inNativeBlit && menu_capflip != nullptr && menu_capflip->current.enabled)
    {
        if (s_capMat == 0)
            s_capMat = ResolveMaterialStrict("button_highlight_end");
        // v83: route header vs footer cap by SCREEN POSITION, not aspect
        // ratio. A clean shallow chamfer needs a TALL/NARROW cap -- the
        // button_highlight_end ramp only renders a clean diagonal when tall,
        // like the 10x75 header cap; a wide/short footer cap renders a near-
        // vertical notch. But a tall/narrow footer cap is "slim" (h>1.5w), so
        // the old aspect test mis-routed it into the header branch (the wrong
        // flip, and the width-10 reversion bug). The header cap sits at the
        // top of the screen and the footer cap at the bottom, so a mid-screen
        // Y split separates them regardless of either cap's aspect. y is in
        // real screen pixels here (same space DrawClassMenuPanels feeds).
        if (s_capMat != 0 && material == s_capMat)
        {
            const float scrH = scrPlaceFullUnsafe.scaleVirtualToFull[1] * 480.0f;
            const bool isFooter = (y > scrH * 0.6f);
            if (isFooter)
            {
                // v84: button_highlight_end only renders a clean chamfer when
                // tall/narrow; a shallow footer ramp needs a WIDE cap, which
                // collapses the texture into the notch (the long-standing
                // footer-shape bug). So drop the texture here and draw the
                // diagonal as a SOLID triangle via R_DrawRotQuad (the same
                // rotated-quad drawer the compass arrows use) -- clean at any
                // angle. The cap hudelem rect (x,y,w,h) is the ramp box: full
                // height at the lip end (left), descending to the base over w;
                // angle = atan(h/w), set by the GSC cap width. menu_footcap_t
                // flips the ramp vertically (down-ramp default vs up-ramp).
                if (s_whiteMat == 0)
                    s_whiteMat = R_RegisterMaterial_fn(4, "white");
                if (s_whiteMat != 0)
                {
                    const bool flipV = (menu_footcap_t != nullptr) && menu_footcap_t->current.enabled;
                    // Triangle as a degenerate quad: the 4th corner repeats the
                    // 3rd so the quad collapses to one triangle whether the
                    // engine fans (0,1,2)+(0,2,3) or strips (0,1,2)+(1,2,3) it.
                    // Winding matches DrawNativeArrow (proven to render).
                    float c[8];
                    if (!flipV)
                    {
                        // down-ramp: top descends to the right (cut top-right).
                        c[0] = x;     c[1] = y;         // TL
                        c[2] = x + w; c[3] = y + h;     // BR
                        c[4] = x;     c[5] = y + h;     // BL
                        c[6] = x;     c[7] = y + h;     // BL (repeat -> triangle)
                    }
                    else
                    {
                        // up-ramp: bottom rises to the right (cut bottom-right).
                        c[0] = x;     c[1] = y;         // TL
                        c[2] = x + w; c[3] = y;         // TR
                        c[4] = x;     c[5] = y + h;     // BL
                        c[6] = x;     c[7] = y + h;     // BL (repeat -> triangle)
                    }
                    R_DrawRotQuad_fn(c, color, s_whiteMat);
                }
                return; // texture cap suppressed
            }
            if (h > w * 1.5f)
            {
                R_DrawStretchPic_Detour.GetOriginal<R_DrawStretchPic_fn_t>()(x, y, w, h, s0, t1, s1, t0, color, material);
                // v71: header cap is a GSC hudelem at sort -2 -- blits BEFORE
                // the sort-999 body text. Piggyback the row panels here so they
                // paint behind the text/(A). DrawClassMenuPanels uses the raw
                // R_DrawStretchPic_fn pointer so it does not re-enter; guard is
                // belt-and-braces.
                if (classmenu_behind != nullptr && classmenu_behind->current.enabled)
                {
                    s_inNativeBlit = true;
                    DrawClassMenuPanels();
                    DrawClassTable();
                    s_inNativeBlit = false;
                }
                return;
            }
        }
    }

    if (!s_inNativeBlit && compass_native != nullptr && compass_native->current.enabled)
    {
        const int mapHandle = RegisterCompassMapMaterial();
        if (mapHandle != 0 && material == mapHandle)
        {
            // v35: real UI menu open (pause/options/team/class). CL_KeyEvent
            // (822DD1E8) gates all menu key routing on KEYCATCH_UI = bit 0x10
            // of the catcher word at 0x82435a18 + client*0x24; the engine
            // sets it for every Menus_OpenByName-style menu and clears it on
            // close (plain spectate = 0 -- the v17 lesson). While set, the
            // whole caster compass leaks over the menu, so SWALLOW the scMap
            // blit itself: skip the original call and every composite layer.
            // Frame-perfect, no GSC involvement.
            const uint32_t catchers = *reinterpret_cast<volatile uint32_t *>(0x82435a18u);
            if ((catchers & 0x10u) != 0)
                return;

            R_DrawStretchPic_Detour.GetOriginal<R_DrawStretchPic_fn_t>()(x, y, w, h, s0, t0, s1, t1, color, material);

            s_inNativeBlit = true;
            DrawNativeSpecCompass(x, y, w, h);
            DrawCasterTeamHeaderBG(); // v132: team header bar + logo
            DrawCasterPanelBG();    // v131: sub-panel background (under bars + text)
            DrawCasterBars();       // v61: HP bars, same render phase as the compass
            DrawCasterEquipIcons(); // v130: equipment icons, same stretch phase
            DrawCasterDeath();      // v130: death graphic, same stretch phase
            s_inNativeBlit = false;
            return;
        }
    }

    R_DrawStretchPic_Detour.GetOriginal<R_DrawStretchPic_fn_t>()(x, y, w, h, s0, t0, s1, t1, color, material);
}

// --- Hide promod's level HUD while the GSC class menu is open ----------------
//
// promod's banner / "Match War" / strat / score are level hudelems
// (newHudElem -> clientNum 0x3FF). Our own menu rows/footer are per-client
// (self createFontString -> clientNum 0). So while classmenu_panels is set
// (GSC raises it on menu open), we zero color.a on every IN-USE clientNum==-1
// element and leave client 0 untouched -- promod's HUD precisely, none of ours.
//
// Same save/restore shape as ApplyMuzzleFlashState: promod sets these alphas
// once, so a plain zero would stick forever. We stash the original alpha on
// first hide and put it back on close. Pool + bound + in-use test lifted from
// gsc_hud_elem.cpp (g_hudelems, 1024, elem.text != 0).
static unsigned char s_savedHudAlpha[1024];
static bool s_savedHudAlphaValid[1024];
static bool s_hudHideApplied = false;

static void ApplyClassMenuHudHide()
{
    const bool want = (classmenu_panels != nullptr) && classmenu_panels->current.enabled;

    if (want)
    {
        for (int i = 0; i < 1024; ++i)
        {
            game_hudelem_s *elem = &g_hudelems[i];
            if (elem->elem.type == 0)        // free / unused slot
                continue;
            if (elem->clientNum != 0x3FF)    // 0x3FF = broadcast/level (promod); 0 = our menu
                continue;
            if (elem->elem.color.a == 0)     // already hidden by something else
                continue;
            if (!s_savedHudAlphaValid[i])
            {
                s_savedHudAlpha[i] = elem->elem.color.a;
                s_savedHudAlphaValid[i] = true;
            }
            elem->elem.color.a = 0;
        }
        s_hudHideApplied = true;
    }
    else if (s_hudHideApplied)
    {
        for (int i = 0; i < 1024; ++i)
        {
            if (!s_savedHudAlphaValid[i])
                continue;
            game_hudelem_s *elem = &g_hudelems[i];
            // Only restore if the slot is still the same in-use element we hid.
            if (elem->elem.type != 0 && elem->clientNum == 0x3FF && elem->elem.color.a == 0)
                elem->elem.color.a = s_savedHudAlpha[i];
            s_savedHudAlphaValid[i] = false;
        }
        s_hudHideApplied = false;
    }
}

// v122: on-screen readout of the compass_map blit rects captured this frame by
// R_DrawStretchPic_Hook (see the capture block there). Green lines at x=10,
// y=300+. Read the values off a screenshot: the GSC scMap rect is the constant
// small one; the ENGINE spectator full-map is the big one that appears only in
// follow-spec. Reset happens here so each frame shows fresh rects.
static void DrawSpecCompassDiag()
{
    if (cg_speccompass_diag == nullptr || !cg_speccompass_diag->current.enabled)
    {
        s_specBlitCount = 0;
        return;
    }
    static Font_s *f = R_RegisterFont("fonts/consoleFont");
    static const float col[4] = {0.4f, 1.0f, 0.6f, 1.0f};
    char line[96];
    float ty = 300.0f;
    sprintf_s(line, sizeof(line), "CMAP blits this frame: %d", s_specBlitCount);
    R_AddCmdDrawText(line, 40, f, 10.0f, ty, 1.0f, 1.0f, 0.0f, col, 0);
    for (int i = 0; i < s_specBlitCount; ++i)
    {
        ty += 20.0f;
        sprintf_s(line, sizeof(line), "%d: x=%.1f y=%.1f w=%.1f h=%.1f", i,
                s_specBlitRects[i][0], s_specBlitRects[i][1],
                s_specBlitRects[i][2], s_specBlitRects[i][3]);
        R_AddCmdDrawText(line, 60, f, 10.0f, ty, 1.0f, 1.0f, 0.0f, col, 0);
    }
    s_specBlitCount = 0;
}


// clientSideEffects first-load fix: detour its register (0x82328470) so we can force
// the value OFF at registration -- BEFORE the createfx gate (0x82328360) reads it at
// client-init. That makes map _fx.gsc (ambient smoke/dust) stay off on FIRST load with
// no map_restart. This is a DATA write to the dvar struct (no JIT issue) via a
// load-time Detour install (works on Xenia, unlike a plain .text store). Register
// prologue is inline-save (mfspr; stw; stwu; lis), no early bl -> detour-safe.
typedef void (*ClientSideEffectsRegister_fn_t)();
Detour ClientSideEffectsRegister_Detour;
void ClientSideEffectsRegister_Hook()
{
    ClientSideEffectsRegister_Detour.GetOriginal<ClientSideEffectsRegister_fn_t>()();
    const uint32_t dvar = *reinterpret_cast<volatile uint32_t *>(0x823bbb3cu);
    if (dvar != 0)
        *reinterpret_cast<volatile unsigned char *>(dvar + 0xcu) = 0;
}

// ============================================================
// IW3 console error capture  (dvar: con_log, default on)
// Com_Error() vsnprintf's its message into the fixed 0x1000-byte
// buffer at 0x82ABF8D0. A failed server spawn (bad gametype, GSC
// runtime error, missing asset) drops to the menu and leaves the
// reason sitting there. We dump it to the Xenia debug log from the
// existing OnCG_DrawActive pass -- i.e. as soon as you load a
// WORKING map after the disconnect -- then clear it so it prints
// once. Search the Xenia log for:  [IW3-LASTERR]
// No detour: pure data read of a global, so no freeze risk.
static dvar_s *con_log = nullptr;

static void ConLog_DumpLastError()
{
    if (con_log == nullptr || !con_log->current.enabled)
        return;
    char *const errBuf = reinterpret_cast<char *>(0x82ABF8D0u);
    if (errBuf[0] == '\0')
        return;
    errBuf[0x0FFF] = '\0';                  // clamp to buffer size
    DbgPrint("[IW3-LASTERR] %s\n", errBuf);
    errBuf[0] = '\0';                       // consume so it prints once
}

// Terminal match exit recovery.
//
// TU4 exitLevel shuts down the local listen server, but after an archive replay
// the local client can remain CA_ACTIVE forever. The resulting state is exact:
// server state 0 at 0x8243F394, client state CA_ACTIVE, cgame time still ticking.
// GSC cannot repair it because server script execution has already ended.
//
// _globallogic arms promod_terminal_exit immediately before exitLevel. Once the
// server is confirmed stopped for two rendered frames, queue the normal client
// disconnect command. The dvar gate keeps remote play and map restarts untouched.
static void XN_RecoverTerminalExit()
{
    static int stoppedFrames = 0;

    if (promod_terminal_exit == nullptr || !promod_terminal_exit->current.enabled)
    {
        stoppedFrames = 0;
        return;
    }

    const connstate_t state = clientUIActives[0].connectionState;
    const unsigned int localServerState = *reinterpret_cast<volatile unsigned int *>(0x8243F394u);

    if (state == CA_DISCONNECTED)
    {
        promod_terminal_exit->current.enabled = false;
        stoppedFrames = 0;
        return;
    }

    if (state != CA_ACTIVE || localServerState != 0)
    {
        stoppedFrames = 0;
        return;
    }

    if (++stoppedFrames < 2)
        return;

    promod_terminal_exit->current.enabled = false;
    stoppedFrames = 0;
    DbgPrint("[codxe][promod] terminal server stopped with client CA_ACTIVE; forcing disconnect\n");
    Cbuf_AddText(0, "disconnect\n");
}

// ============================================================
// v123 BOOT-FREEZE BISECT (temporary diagnostic scaffolding)
//
// Symptom: Xenia freezes at the loading/shader screen. xenia.log stops after
// "Plugin: Registering module: Events" and never prints "Registering module: cg".
// RegisterModule() prints AFTER its argument is constructed, so the hang is
// inside cg::cg() itself.
//
// XN_CGCTOR_TRACE      1 = print a checkpoint before every engine call in the
//                          ctor. The last "[cgctor] NN" line in xenia.log names
//                          the exact statement that hangs.
// XN_HOOK_STRETCHPIC   0 = do not install the R_DrawStretchPic detour (0x8216BAE8).
// XN_HOOK_CSFX         0 = do not install the ClientSideEffectsRegister detour
//                          (0x82328470).
//
// These two detours are the ONLY ones in this ctor that stock codxe does not
// have, so they are the prime suspects. Both default ON here so this build is
// behaviour-identical to the current one and only adds logging. If the log stops
// at checkpoint 03, set XN_HOOK_STRETCHPIC to 0 and rebuild; if it stops at 09,
// set XN_HOOK_CSFX to 0 and rebuild.
//
// NOTE while a hook is compiled out: STRETCHPIC off = no caster compass, no
// class-menu panels/caps, no caster bars. CSFX off = map createfx runs normally.
// Both are expected; this is a diagnostic build, not a shipping one.
//
// Remove this whole block (and the XN_CP calls) once the freeze is pinned.
// ============================================================
// (toggles + macros now live at the top of the file)

cg::cg()
{
    // BUILD STAMP -- if xenia.log does not contain this exact line, the DLL that
    // is running is NOT this file. Bump the string on every rebuild.
    DbgPrint("[cgctor] BUILD v126  XN_DEFER_STRINGS=%d  XN_HOOK_STRETCHPIC=%d  XN_HOOK_CSFX=%d\n",
             (int)XN_DEFER_STRINGS, (int)XN_HOOK_STRETCHPIC, (int)XN_HOOK_CSFX);
    XN_CP(0, "enter");

    // Strings must not be registered here (attach time). Queue them for
    // Com_InitDvars. Events is constructed before cg, so the detour is already in.
    XN_CP(0, "queue string dvars on Com_InitDvars");
    Events::OnDvarInit(RegisterStringDvars);
    XN_CP(1, "install Menus_OpenByName");
    Menus_OpenByName_Detour = Detour(Menus_OpenByName, Menus_OpenByName_Hook);
    Menus_OpenByName_Detour.Install();

    XN_CP(2, "install UI_DrawBuildNumber");
    UI_DrawBuildNumber_Detour = Detour(UI_DrawBuildNumber, UI_DrawBuildNumber_Hook);
    UI_DrawBuildNumber_Detour.Install();

    // v24: 2D-pass execution point for the native spec compass. Prologue
    // verified branch-free for the 4-instruction relocation window (see the
    // comment block above R_DrawStretchPic_Hook).
#if XN_HOOK_STRETCHPIC
    XN_CP(3, "install R_DrawStretchPic 8216BAE8");
    R_DrawStretchPic_Detour = Detour(reinterpret_cast<void *>(0x8216BAE8u),
                                     reinterpret_cast<const void *>(R_DrawStretchPic_Hook));
    R_DrawStretchPic_Detour.Install();

    // [xenon] spectator killfeed team colors (R_AddCmdDrawText 0x8216C0B8, see
    // the hook block above R_DrawStretchPic_Detour).
    R_AddCmdDrawText_Detour = Detour(reinterpret_cast<void *>(0x8216C0B8u),
                                     reinterpret_cast<const void *>(R_AddCmdDrawText_Hook));
    R_AddCmdDrawText_Detour.Install();

    // [xenon] killfeed recolor second net (see SCR_DrawSmallStringExt_Hook).
    SCR_DrawSmallStringExt_Detour = Detour(reinterpret_cast<void *>(0x822C9B88u),
                                           reinterpret_cast<const void *>(SCR_DrawSmallStringExt_Hook));
    SCR_DrawSmallStringExt_Detour.Install();

    // [xenon] killfeed third net (0x8216BDA8 / 0x8216BF28) DISABLED: the
    // 17-slot arg forwarding froze the game on bot spawn (nametag/HUD text
    // burst through this pipeline; a calling-convention mismatch corrupts the
    // stack). Hooks kept in source for reference; not installed.
    XN_CP(4, "R_DrawStretchPic installed");
#else
    XN_CP(3, "R_DrawStretchPic SKIPPED (XN_HOOK_STRETCHPIC 0)");
#endif

    // Default to true for idle gun sway
    // This is the default behavior in the original game.
    XN_CP(5, "dvar bg_bobIdle");
    XN_DV("bg_bobIdle");
    bg_bobIdle = Dvar_RegisterBool("bg_bobIdle", true, 0, "Idle gun sway");

    XN_CP(6, "install BG_CalculateWeaponPosition_IdleAngles");
    BG_CalculateWeaponPosition_IdleAngles_Detour =
        Detour(BG_CalculateWeaponPosition_IdleAngles, BG_CalculateWeaponPosition_IdleAngles_Hook);
    BG_CalculateWeaponPosition_IdleAngles_Detour.Install();

    XN_CP(7, "install BG_CalculateView_IdleAngles");
    BG_CalculateView_IdleAngles_Detour = Detour(BG_CalculateView_IdleAngles, BG_CalculateView_IdleAngles_Hook);
    BG_CalculateView_IdleAngles_Detour.Install();

    XN_CP(8, "install R_DrawAllDynEnt");
    R_DrawAllDynEnt_Detour = Detour(R_DrawAllDynEnt, R_DrawAllDynEnt_Hook);
    R_DrawAllDynEnt_Detour.Install();

    XN_DV("r_drawDynEnts");
    Dvar_RegisterBool("r_drawDynEnts", true, 0, "Draw dynamic entities");

    // Force clientSideEffects OFF at registration so map createfx (_fx.gsc) stays off
    // on first load with no map_restart. See ClientSideEffectsRegister_Hook.
#if XN_HOOK_CSFX
    XN_CP(9, "install ClientSideEffectsRegister 82328470");
    ClientSideEffectsRegister_Detour = Detour(reinterpret_cast<void *>(0x82328470u),
                                              reinterpret_cast<const void *>(ClientSideEffectsRegister_Hook));
    ClientSideEffectsRegister_Detour.Install();
    XN_CP(10, "ClientSideEffectsRegister installed");
#else
    XN_CP(9, "ClientSideEffectsRegister SKIPPED (XN_HOOK_CSFX 0)");
#endif

    // Muzzle flash toggle. Applied by nulling weaponDef->viewFlashEffect as data
    // from the OnCG_DrawActive event (no detour, no runtime code patch).
    XN_CP(11, "dvar block A (weapon toggles)");
    XN_DV("cg_no_muzzleflash");
    cg_no_muzzleflash = Dvar_RegisterBool("cg_no_muzzleflash", true, 0, "Disable first-person muzzle flash (v4: default ON, GSC-independent)");

    XN_DV("con_log");
    con_log = Dvar_RegisterBool("con_log", true, 0,
        "Dump last IW3 Com_Error message to the debug log on map load");

    // Gun firing smoke/glow toggle. Nulls a SECOND first-person view-model effect
    // (weaponDef + 0x6a8), separate from the muzzle flash, played by
    // CG_AddViewModelWeapon via Function_82312428. Candidate for the barrel smoke/
    // glow PC ProMod removes. Data-null from OnCG_DrawActive, engine-guarded.
    XN_DV("cg_no_gunsmoke");
    cg_no_gunsmoke = Dvar_RegisterBool("cg_no_gunsmoke", true, 0, "Disable first-person gun firing smoke/glow weaponDef+0x6a8 (v4: default ON)");

    // ADS bob suppression. Nulls adsBobFactor (0x448) + adsViewBobMult (0x44C)
    // per weapon as data from OnCG_DrawActive (no detour, no .text patch), so
    // the scope holds steady when strafing. bg_bobMax does not gate the scope.
    XN_DV("cg_steady_ads");
    cg_steady_ads = Dvar_RegisterBool("cg_steady_ads", false, 0,
        "Remove ADS weapon bob/roll (adsBobFactor 0x448 + adsViewBobMult 0x44C) so the scope holds steady when strafing");
    XN_DV("cg_steady_ads_sway");
    cg_steady_ads_sway = Dvar_RegisterBool("cg_steady_ads_sway", false, 0,
    "Remove ADS sway scales (adsSwayPitch/Yaw/Horiz/Vert 0x4D0-0x4DC) for full steady scope");

    // Drop scope on rechamber (ProMod bolt snipers). Writes weaponDef+0x4F0
    // (rechamberWhileAds) = 0 on boltAction weapons so the scope drops after each
    // shot instead of holding through the bolt cycle. Data-write from
    // OnCG_DrawActive, no detour; 0x4F0 is re-read by the ADS advancer (823310E0,
    // out of PM_Weapon) every pmove frame.
    XN_DV("cg_drop_scope");
    cg_drop_scope = Dvar_RegisterBool("cg_drop_scope", false, 0,
        "ProMod bolt snipers: drop the scope after each shot (weaponDef+0x4F0 rechamberWhileAds = 0)");
    XN_DV("cg_drop_scope_diag");
    cg_drop_scope_diag = Dvar_RegisterBool("cg_drop_scope_diag", false, 0,
        "Diagnostic: list boltAction weapons with name + boltAction/aimDownSight/rechamberWhileAds/0x530");

    XN_DV("cg_promod_weapons");
    cg_promod_weapons = Dvar_RegisterBool("cg_promod_weapons", false, 0,
        "ProMod native weaponDef writer: damage/min/ranges/locs + feel (fireTime 0x36C / rechamber 0x370-0x374 / adsTrans 0x484-0x488 / hipSpread 0x450-0x47C)");
    XN_DV("cg_vm_hide");
    cg_vm_hide = Dvar_RegisterBool("cg_vm_hide", false, 0,
        "Hide primary viewmodel (gun) this frame; GSC drives a respawn window to mask the camo double-raise");
    XN_DV("cg_promod_weapons_diag");
    cg_promod_weapons_diag = Dvar_RegisterBool("cg_promod_weapons_diag", false, 0,
        "Diagnostic: live damage/minDamage/ranges/loc for tracked weapons (reads stock when writer off)");

    XN_DV("cg_reticle_size");
    cg_reticle_size = Dvar_RegisterInt("cg_reticle_size", 0, 0, 256, 0,
        "Crosshair reticleSideSize, all weapons (0 = stock; bigger = bigger + ticks)");
    XN_DV("cg_reticle_center");
    cg_reticle_center = Dvar_RegisterInt("cg_reticle_center", -1, -1, 256, 0,
        "Crosshair reticleCenterSize (-1 = leave stock)");
    XN_DV("cg_reticle_off");
    cg_reticle_off = Dvar_RegisterInt("cg_reticle_off", 0x244, 0, 2048, 0,
        "weaponDef offset of reticleCenterSize (side = +4); confirm with cg_reticle_diag");
    XN_DV("cg_reticle_diag");
    cg_reticle_diag = Dvar_RegisterBool("cg_reticle_diag", false, 0,
        "Scan weaponDef 0x230..0x25C for the reticle triple (mp5_mp)");

    XN_CP(12, "dvar block B (menu/panel)");
    XN_DV("menu_capflip");
    menu_capflip = Dvar_RegisterBool("menu_capflip", false, 0,
        "GSC: class menu open -> V-flip button_highlight_end caps (native bottom-right chamfer)");

    // v67 class-menu faded row panels. classmenu_panels/idx/n are published by
    // GSC; the rest are layout knobs (GSC virtual 640x480 units) so you can
    // calibrate from a screenshot via a GSC redeploy, no DLL rebuild.
    XN_DV("classmenu_panels");
    classmenu_panels = Dvar_RegisterBool("classmenu_panels", false, 0, "GSC: class menu open -> draw faded row panels");
    XN_DV("classmenu_behind");
    classmenu_behind = Dvar_RegisterBool("classmenu_behind", true, 0, "Draw class panels behind text (piggyback header-cap blit) vs on-top");
    XN_DV("classmenu_cap");
    classmenu_cap  = Dvar_RegisterBool("classmenu_cap", true, 0, "Draw native chamfered left cap on class panels");
    XN_DV("classmenu_capw");
    classmenu_capw = Dvar_RegisterInt("classmenu_capw", 5, 0, 100, 0, "Chamfer cap width, per-mille of screen W");
    XN_DV("classmenu_caps");
    classmenu_caps = Dvar_RegisterBool("classmenu_caps", true, 0, "Chamfer cap: mirror horizontally (chamfer to the left)");
    XN_DV("classmenu_capt");
    classmenu_capt = Dvar_RegisterBool("classmenu_capt", false, 0, "Chamfer cap: mirror vertically (flip chamfer top/bottom)");
    XN_DV("menu_footcap_t");
    menu_footcap_t = Dvar_RegisterBool("menu_footcap_t", false, 0, "Footer ramp (v84 triangle): 0 = down-ramp (cut top-right), 1 = up-ramp");
    XN_DV("menu_footcap_s");
    menu_footcap_s = Dvar_RegisterBool("menu_footcap_s", false, 0, "Footer cap: unused with the v84 solid-triangle ramp");
    XN_DV("classmenu_capright");
    classmenu_capright = Dvar_RegisterBool("classmenu_capright", true, 0, "Chamfer cap on the right (text) end vs the left end");
    XN_DV("classmenu_cr");
    classmenu_cr = Dvar_RegisterInt("classmenu_cr", 150, 0, 255, 0, "Panel colour red (0-255)");
    XN_DV("classmenu_cg");
    classmenu_cg = Dvar_RegisterInt("classmenu_cg", 165, 0, 255, 0, "Panel colour green (0-255)");
    XN_DV("classmenu_cb");
    classmenu_cb = Dvar_RegisterInt("classmenu_cb", 175, 0, 255, 0, "Panel colour blue (0-255)");
    XN_DV("classmenu_idx");
    classmenu_idx = Dvar_RegisterInt("classmenu_idx", -1, -1, 16, 0, "GSC: selected class row index");
    XN_DV("classmenu_skip");
    classmenu_skip = Dvar_RegisterInt("classmenu_skip", -1, -1, 16, 0, "GSC: row index whose panel is skipped (spacer row); -1 = none");
    XN_DV("classmenu_n");
    classmenu_n = Dvar_RegisterInt("classmenu_n", 7, 1, 16, 0, "GSC: class row count");
    XN_DV("classmenu_sep");
    classmenu_sep = Dvar_RegisterInt("classmenu_sep", 4, -1, 16, 0, "Separator after this row index (-1 none); 4 = after Secondary");
    XN_DV("classmenu_seph");
    classmenu_seph = Dvar_RegisterInt("classmenu_seph", 2, 1, 60, 0, "Separator divider thickness (480-space px)");
    XN_DV("classmenu_sepw");
    classmenu_sepw = Dvar_RegisterInt("classmenu_sepw", 100, 5, 100, 0, "Separator divider length as pct of the tucked span (100 = reaches the panel left edge; <100 pulls the left end in)");
    XN_DV("classmenu_sepgap");
    classmenu_sepgap = Dvar_RegisterInt("classmenu_sepgap", 0, 0, 80, 0, "Group gap in 480-space units inserted before rows past classmenu_sep, to seat the divider in a native-style gap. Read by panels, the (A) glyph, and GSC text. GSC-tunable.");
    XN_DV("classmenu_sepa");
    classmenu_sepa = Dvar_RegisterInt("classmenu_sepa", 45, 0, 100, 0, "Separator divider alpha pct, independent of row base alpha");
    XN_DV("classmenu_sepfade");
    classmenu_sepfade = Dvar_RegisterBool("classmenu_sepfade", false, 0, "Separator fade: 0 = SOLID opaque bar (default), 1 = horizontal gradient fade. Both use the tucked shape.");
    XN_DV("ctbl_on");
    ctbl_on     = Dvar_RegisterBool("ctbl_on", true, 0, "Draw weapon-table chrome (cells+glow+shadow+frame) in the DLL");
    XN_DV("ctbl_px");
    ctbl_px     = Dvar_RegisterInt("ctbl_px", 918, 0, 1000, 0, "Table right edge (per-mille of screen W)");
    XN_DV("ctbl_pw");
    ctbl_pw     = Dvar_RegisterInt("ctbl_pw", 290, 1, 1000, 0, "Table panel width (per-mille of W)");
    XN_DV("ctbl_py");
    ctbl_py     = Dvar_RegisterInt("ctbl_py", 190, 0, 1000, 0, "Primary panel top (per-mille of H)");
    XN_DV("ctbl_ph");
    ctbl_ph     = Dvar_RegisterInt("ctbl_ph", 200, 1, 1000, 0, "Panel height (per-mille of H)");
    XN_DV("ctbl_gap");
    ctbl_gap    = Dvar_RegisterInt("ctbl_gap", 12, 0, 200, 0, "Gap between panels (per-mille of H)");
    XN_DV("ctbl_gh");
    ctbl_gh     = Dvar_RegisterInt("ctbl_gh", 90, 1, 1000, 0, "Grenade strip height (per-mille of H)");
    XN_DV("ctbl_ca");
    ctbl_ca     = Dvar_RegisterInt("ctbl_ca", 4, 0, 40, 0, "Separator bar thickness (480-space px)");
    XN_DV("ctbl_glowa");
    ctbl_glowa  = Dvar_RegisterInt("ctbl_glowa", 80, 0, 100, 0, "Separator center-glow alpha (pct)");
    XN_DV("ctbl_shada");
    ctbl_shada  = Dvar_RegisterInt("ctbl_shada", 45, 0, 100, 0, "Side shadow alpha (pct)");
    XN_DV("ctbl_framea");
    ctbl_framea = Dvar_RegisterInt("ctbl_framea", 30, 0, 100, 0, "Separator base-line alpha (pct)");
    XN_DV("ctbl_gapa");
    ctbl_gapa   = Dvar_RegisterInt("ctbl_gapa", 35, 0, 100, 0, "Interior gap-fill grey alpha (pct), kills black bands under primary/secondary");
    XN_DV("ctbl_flip");
    ctbl_flip   = Dvar_RegisterBool("ctbl_flip", false, 0, "Flip every gradient direction (center glow + side shadows) if it reads inverted");
    XN_DV("classmenu_px");
    classmenu_px = Dvar_RegisterInt("classmenu_px", 244, 0, 1000, 0, "Panel right edge (per-mille of screen width)");
    XN_DV("classmenu_pw");
    classmenu_pw = Dvar_RegisterInt("classmenu_pw", 175, 5, 1000, 0, "Panel width (per-mille of screen width)");
    XN_DV("classmenu_py");
    classmenu_py = Dvar_RegisterInt("classmenu_py", 360, 0, 1000, 0, "First-row panel top (per-mille of screen height)");
    XN_DV("classmenu_pitch");
    classmenu_pitch = Dvar_RegisterInt("classmenu_pitch", 34, 1, 200, 0, "Row pitch (per-mille of screen height)");
    XN_DV("classmenu_ph");
    classmenu_ph = Dvar_RegisterInt("classmenu_ph", 28, 1, 200, 0, "Panel height (per-mille of screen height)");
    XN_DV("classmenu_solid");
    classmenu_solid = Dvar_RegisterInt("classmenu_solid", 60, 0, 100, 0, "Solid body width as pct of panel (rest fades left)");
    XN_DV("classmenu_fade");
    classmenu_fade = Dvar_RegisterBool("classmenu_fade", false, 0, "Flip the left fade strip if it fades the wrong way");
    XN_DV("classmenu_a0");
    classmenu_a0 = Dvar_RegisterInt("classmenu_a0", 45, 0, 100, 0, "Panel alpha pct, unselected rows");
    XN_DV("classmenu_a1");
    classmenu_a1 = Dvar_RegisterInt("classmenu_a1", 80, 0, 100, 0, "Panel alpha pct, selected row");

    XN_DV("classmenu_glyph");
    classmenu_glyph = Dvar_RegisterBool("classmenu_glyph", true, 0,
        "Draw the native select-button (A) glyph at the selected row via DLL text");
    XN_DV("classmenu_glyph_font");
    classmenu_glyph_font = Dvar_RegisterInt("classmenu_glyph_font", 5, 0, 6, 0,
        "Select-glyph font: 0 console 1 small 2 normal 3 bold 4 objective 5 big 6 extraBig");
    XN_DV("classmenu_glyph_x");
    classmenu_glyph_x = Dvar_RegisterInt("classmenu_glyph_x", 360, -200, 2000, 0,
        "Select-glyph x (R_AddCmdDrawText text space)");
    XN_DV("classmenu_glyph_y");
    classmenu_glyph_y = Dvar_RegisterInt("classmenu_glyph_y", 300, 0, 2000, 0,
        "Select-glyph y of row 0 (text space)");
    XN_DV("classmenu_glyph_dy");
    classmenu_glyph_dy = Dvar_RegisterInt("classmenu_glyph_dy", 30, 1, 200, 0,
        "Select-glyph row pitch (text space)");
    XN_DV("classmenu_glyph_scale");
    classmenu_glyph_scale = Dvar_RegisterInt("classmenu_glyph_scale", 100, 10, 400, 0,
        "Select-glyph text scale, percent");
    XN_DV("classmenu_glyph_dump");
    classmenu_glyph_dump = Dvar_RegisterBool("classmenu_glyph_dump", true, 0,
        "Dump the resolved select-glyph string bytes as hex on-screen (probe)");

    XN_DV("ct_name_x");
    ct_name_x = Dvar_RegisterInt("ct_name_x", 620, -200, 2000, 0,
        "Class-table name x (R_AddCmdDrawText text space)");
    XN_DV("ct_name_py");
    ct_name_py = Dvar_RegisterInt("ct_name_py", 265, 0, 2000, 0,
        "Class-table primary name y (text space)");
    XN_DV("ct_name_sy");
    ct_name_sy = Dvar_RegisterInt("ct_name_sy", 476, 0, 2000, 0,
        "Class-table side-arm name y (text space)");
    XN_DV("ct_name_scale");
    ct_name_scale = Dvar_RegisterInt("ct_name_scale", 110, 10, 400, 0,
        "Class-table name text scale, percent");
    XN_DV("ct_name_font");
    ct_name_font = Dvar_RegisterInt("ct_name_font", 4, 0, 6, 0,
        "Class-table name font: 0 console 1 small 2 normal 3 bold 4 objective 5 big 6 extraBig");

#if !XN_DEFER_STRINGS
    XN_DV("ct_camo");
    Dvar_RegisterString("ct_camo", "", DVAR_FLAG_NONE,
        "Class-table camo material name (GSC publishes; empty = none/grey)");
#endif
    XN_DV("ct_camo_a");
    ct_camo_a = Dvar_RegisterInt("ct_camo_a", 85, 0, 100, 0,
        "Class-table camo alpha, percent");
    XN_DV("ct_camo_tile");
    ct_camo_tile = Dvar_RegisterInt("ct_camo_tile", 100, 20, 400, 0,
        "Class-table camo tile size, percent of cell height (square tiles)");

    XN_CP(13, "dvar block C (compass/caster)");
    XN_DV("compass_group0");
    compass_group0 = Dvar_RegisterBool("compass_group0", false, 0, "Retired: legacy follow-spec HUD group force (no-op)");
    XN_DV("compass_spec_hide");
    compass_spec_hide = Dvar_RegisterBool("compass_spec_hide", false, 0,
        "INERT in v122 (v121 0x4e508 write retired: killcam flag). GSC sets 1 while the host casts; v123 swallow will consume it");
    XN_DV("cg_speccompass_diag");
    cg_speccompass_diag = Dvar_RegisterBool("cg_speccompass_diag", false, 0,
        "Print every compass_map blit rect on screen (measure engine map vs GSC scMap for the v123 swallow)");

    // v24 native spec compass: enabled by GSC (caster_radar) while casting;
    // drawn from the R_DrawStretchPic detour when the GSC scMap blit is seen.
    XN_DV("compass_native");
    compass_native = Dvar_RegisterBool("compass_native", false, 0,
        "Draw native engine compass blips over the GSC caster map (set by GSC while casting)");
    XN_DV("compass_native_bg");
    compass_native_bg = Dvar_RegisterBool("compass_native_bg", true, 0,
        "Draw the native compass map texture under the blips, aspect-fitted like the arrows (v28 default on)");
    XN_DV("compass_native_mode");
    compass_native_mode = Dvar_RegisterInt("compass_native_mode", 1, 0, 1, 0,
        "Native spec compass projection: 0=player-centered, 1=static full-map");
    XN_DV("compass_native_x");
    compass_native_x = Dvar_RegisterInt("compass_native_x", 16, -2000, 2000, 0,
        "Native spec compass rect X");
    XN_DV("compass_native_y");
    compass_native_y = Dvar_RegisterInt("compass_native_y", 16, -2000, 2000, 0,
        "Native spec compass rect Y");
    XN_DV("compass_native_size");
    compass_native_size = Dvar_RegisterInt("compass_native_size", 180, 8, 1024, 0,
        "Native spec compass rect size (square, w=h)");
    XN_DV("compass_native_align");
    compass_native_align = Dvar_RegisterInt("compass_native_align", 0, 0, 7, 0,
        "Native spec compass rect horz/vert align enum (0-7)");

    // v24: caster_dots default OFF so the native actor blips (arrows + enemy
    // dots, fn 82322868) draw instead of the v21 red-square fallback.
    XN_DV("caster_dots");
    caster_dots = Dvar_RegisterBool("caster_dots", false, 0,
        "Fallback DLL draw: all players as red dots instead of native team blips");
    XN_DV("caster_dot_size");
    caster_dot_size = Dvar_RegisterInt("caster_dot_size", 6, 1, 64, 0,
        "Fallback DLL draw: dot size (projected units)");

    XN_DV("caster_obj_size");
    caster_obj_size = Dvar_RegisterInt("caster_obj_size", 24, 4, 96, 0,
        "Caster objective icon size (sites, flags, radios, bomb), projected units");

    XN_DV("caster_arrow_friendly");
    caster_arrow_friendly = Dvar_RegisterInt("caster_arrow_friendly", 32, 4, 96, 0,
        "Caster map team arrow size (swap-scoped to the caster draw only)");
    XN_DV("caster_arrow_player");
    caster_arrow_player = Dvar_RegisterInt("caster_arrow_player", 44, 4, 96, 0,
        "Caster map followed-player arrow size (swap-scoped to the caster draw only)");

    XN_DV("caster_font");
    caster_font = Dvar_RegisterInt("caster_font", 0, 0, 6, 0,
        "Stat table font: 0 console 1 small 2 normal 3 bold 4 objective 5 big 6 extraBig");

    XN_DV("caster_arrows");
    caster_arrows = Dvar_RegisterBool("caster_arrows", true, 0,
        "Draw caster blips as native-styled rotated arrows (off: plain square dots)");

    // v23 caster radar publisher: DLL publishes the static compass projection
    // basis once per map; GSC uses it for objective markers (and the dots, when
    // they existed).
    XN_DV("caster_publish");
    caster_publish = Dvar_RegisterBool("caster_publish", true, 0,
        "Publish compass projection basis (caster_wox/woy/wsx/wsy/nx/ny) for the GSC caster radar");

    XN_DV("xn_fk_active");
    xn_fk_active = Dvar_RegisterInt("xn_fk_active", 0, 0, 1, 0,
        "GSC: 1 during the round-winning final killcam (set in _globallogic::xn_header_hide_in_fk)");

    XN_DV("caster_followed");
    caster_followed = Dvar_RegisterInt("caster_followed", -1, -1, 63, 0,
        "Followed client slot while spectating, -1 when none (published by the DLL)");

    // v45 stat-column dvars. The string itself is GSC-registered via setdvar;
    // only the positions live here. Defaults calibrated from the NDIAG line
    // in the ~1024x768 text space; tune from GSC with setdvar (no rebuild).
#if !XN_DEFER_STRINGS
    XN_DV("caster_stats");
    Dvar_RegisterString("caster_stats", "", DVAR_FLAG_NONE,
        "10 pipe-separated stat row strings (rows 0-4 allies col, 5-9 axis col); empty = off");
#endif
    // v47: recalibrated from on-screen measurements (text space is
    // ~1.5 px per unit at 1080p, not the v45 estimate).
    XN_DV("caster_stats_xl");
    caster_stats_xl = Dvar_RegisterInt("caster_stats_xl", 265, -200, 2000, 0,
        "Stat column x, allies side (text space)");
    XN_DV("caster_stats_xr");
    caster_stats_xr = Dvar_RegisterInt("caster_stats_xr", 950, -200, 2000, 0,
        "Stat column x, axis side (text space)");
    XN_DV("caster_stats_y");
    caster_stats_y = Dvar_RegisterInt("caster_stats_y", 430, 0, 2000, 0,
        "Stat rows base y (text space)");
    XN_DV("caster_stats_dy");
    caster_stats_dy = Dvar_RegisterInt("caster_stats_dy", 27, 1, 200, 0,
        "Stat row pitch (text space)");

    XN_DV("caster_stats_dx");
    caster_stats_dx = Dvar_RegisterInt("caster_stats_dx", 45, 5, 400, 0,
        "Gap between the K and D stat sub-columns (text space)");
    XN_DV("caster_stats_hdr");
    caster_stats_hdr = Dvar_RegisterBool("caster_stats_hdr", true, 0,
        "Draw the Kills / Deaths header row above the stat columns");
#if !XN_DEFER_STRINGS
    XN_DV("caster_hp");
    Dvar_RegisterString("caster_hp", "", DVAR_FLAG_NONE,
        "v60: 10 pipe fields, int hp 1-100 per visible bar, empty = hidden");
#endif
#if !XN_DEFER_STRINGS
    XN_DV("caster_bar_rgb1");
    Dvar_RegisterString("caster_bar_rgb1", "0.25 0.5 0.95", DVAR_FLAG_NONE,
        "v60: allies bar color, r g b floats");
#endif
#if !XN_DEFER_STRINGS
    XN_DV("caster_bar_rgb2");
    Dvar_RegisterString("caster_bar_rgb2", "0.9 0.2 0.2", DVAR_FLAG_NONE,
        "v60: axis bar color, r g b floats");
#endif
    XN_DV("caster_bar_xl");
    caster_bar_xl = Dvar_RegisterInt("caster_bar_xl", 40, -200, 2000, 0, "v60 allies bar left edge px");
    XN_DV("caster_bar_xr");
    caster_bar_xr = Dvar_RegisterInt("caster_bar_xr", 1240, -200, 2000, 0, "v60 axis bar right edge px");
    XN_DV("caster_bar_y");
    caster_bar_y = Dvar_RegisterInt("caster_bar_y", 399, 0, 2000, 0, "v60 bar row0 top px");
    XN_DV("caster_bar_dy");
    caster_bar_dy = Dvar_RegisterInt("caster_bar_dy", 27, 1, 200, 0, "v60 bar row step px");
    XN_DV("caster_bar_w");
    caster_bar_w = Dvar_RegisterInt("caster_bar_w", 300, 10, 1000, 0, "v60 full bar width px");
    XN_DV("caster_bar_h");
    caster_bar_h = Dvar_RegisterInt("caster_bar_h", 21, 2, 100, 0, "v60 bar height px");
    XN_DV("caster_bar_cap");
    caster_bar_cap = Dvar_RegisterInt("caster_bar_cap", 14, 0, 100, 0, "v60 cap width px");
    XN_DV("caster_hdr_scale");
    caster_hdr_scale = Dvar_RegisterInt("caster_hdr_scale", 100, 25, 150, 0,
        "Header text scale, percent of the stat row size");

    // v130 sub-panel toggles + geometry.
    XN_DV("caster_panel");
    caster_panel = Dvar_RegisterBool("caster_panel", true, 0,
        "v130: draw the CoD2-style sub-panel row (weapon/round kills/equip + K/D)");
    XN_DV("caster_stats_legacy");
    caster_stats_legacy = Dvar_RegisterBool("caster_stats_legacy", false, 0,
        "v130: also draw the old standalone K/D columns (off = K/D lives in the panel)");
    XN_DV("caster_panel_xl");
    caster_panel_xl = Dvar_RegisterInt("caster_panel_xl", 265, -200, 2000, 0, "v130 allies panel base x (text space)");
    XN_DV("caster_panel_xr");
    caster_panel_xr = Dvar_RegisterInt("caster_panel_xr", 950, -200, 2000, 0, "v130 axis panel base x (text space)");
    XN_DV("caster_panel_y");
    caster_panel_y = Dvar_RegisterInt("caster_panel_y", 430, 0, 2000, 0, "v130 panel row0 baseline (text space)");
    XN_DV("caster_panel_dy");
    caster_panel_dy = Dvar_RegisterInt("caster_panel_dy", 27, 1, 200, 0, "v130 panel row pitch");
    XN_DV("caster_panel_scale");
    caster_panel_scale = Dvar_RegisterInt("caster_panel_scale", 90, 25, 200, 0, "v130 panel text scale percent");
    XN_DV("caster_panel_dx_weap");
    caster_panel_dx_weap = Dvar_RegisterInt("caster_panel_dx_weap", 50, 0, 800, 0, "v130 weapon column offset from base x");
    XN_DV("caster_panel_dx_rk");
    caster_panel_dx_rk = Dvar_RegisterInt("caster_panel_dx_rk", 130, 0, 800, 0, "v130 round-kill column offset");
    XN_DV("caster_panel_dx_equip");
    caster_panel_dx_equip = Dvar_RegisterInt("caster_panel_dx_equip", 175, 0, 800, 0, "v130 equipment column offset");
    XN_DV("caster_panel_rk_xl");
    caster_panel_rk_xl = Dvar_RegisterInt("caster_panel_rk_xl", 0, 0, 2000, 0, "v133 allies +N absolute x (0 = use dx_rk offset)");
    XN_DV("caster_panel_rk_xr");
    caster_panel_rk_xr = Dvar_RegisterInt("caster_panel_rk_xr", 0, 0, 2000, 0, "v133 axis +N absolute x (0 = use dx_rk offset)");
    XN_DV("caster_panel_ax_weap");
    caster_panel_ax_weap = Dvar_RegisterInt("caster_panel_ax_weap", 0, 0, 2000, 0, "v134 axis weapon offset from panel base (mirror allies spacing)");
    XN_DV("caster_panel_ax_rk");
    caster_panel_ax_rk = Dvar_RegisterInt("caster_panel_ax_rk", 190, 0, 2000, 0, "v134 axis +N offset from panel base (weapon-first layout)");
    XN_DV("caster_panel_ax_kd");
    caster_panel_ax_kd = Dvar_RegisterInt("caster_panel_ax_kd", 240, 0, 2000, 0, "v134 axis K/D offset from panel base (K/D at name edge)");
    XN_DV("caster_panel_ax_dy");
    caster_panel_ax_dy = Dvar_RegisterInt("caster_panel_ax_dy", 0, -200, 200, 0, "v134 axis stat-row vertical nudge (0 = same y as allies)");
    XN_DV("caster_panel_charw");
    caster_panel_charw = Dvar_RegisterInt("caster_panel_charw", 9, 1, 40, 0, "v135 est char width px @ scale 1.0 for axis right-alignment");
    XN_DV("caster_death_xl");
    caster_death_xl = Dvar_RegisterInt("caster_death_xl", 40, -200, 2000, 0, "v130 death graphic allies x (render px)");
    XN_DV("caster_death_xr");
    caster_death_xr = Dvar_RegisterInt("caster_death_xr", 1240, -200, 2000, 0, "v130 death graphic axis right edge (render px)");
    XN_DV("caster_death_y");
    caster_death_y = Dvar_RegisterInt("caster_death_y", 399, 0, 2000, 0, "v130 death graphic row0 top (render px)");
    XN_DV("caster_death_dy");
    caster_death_dy = Dvar_RegisterInt("caster_death_dy", 27, 1, 200, 0, "v130 death graphic row pitch");
    XN_DV("caster_death_w");
    caster_death_w = Dvar_RegisterInt("caster_death_w", 24, 2, 400, 0, "v130 death graphic width px");
    XN_DV("caster_death_h");
    caster_death_h = Dvar_RegisterInt("caster_death_h", 21, 2, 400, 0, "v130 death graphic height px");
    XN_DV("caster_equip_xl");
    caster_equip_xl = Dvar_RegisterInt("caster_equip_xl", 350, -200, 2000, 0, "v130 equip icons allies x (render px)");
    XN_DV("caster_equip_xr");
    caster_equip_xr = Dvar_RegisterInt("caster_equip_xr", 930, -200, 2000, 0, "v130 equip icons axis right edge (render px)");
    XN_DV("caster_equip_y");
    caster_equip_y = Dvar_RegisterInt("caster_equip_y", 399, 0, 2000, 0, "v130 equip icons row0 top (render px)");
    XN_DV("caster_equip_dy");
    caster_equip_dy = Dvar_RegisterInt("caster_equip_dy", 27, 1, 200, 0, "v130 equip icons row pitch");
    XN_DV("caster_equip_w");
    caster_equip_w = Dvar_RegisterInt("caster_equip_w", 18, 2, 200, 0, "v130 equip icon width px");
    XN_DV("caster_equip_h");
    caster_equip_h = Dvar_RegisterInt("caster_equip_h", 18, 2, 200, 0, "v130 equip icon height px");
    XN_DV("caster_equip_gap");
    caster_equip_gap = Dvar_RegisterInt("caster_equip_gap", 22, 0, 200, 0, "v130 gap between the two equip icons");
    XN_DV("caster_panelbg");
    caster_panelbg = Dvar_RegisterBool("caster_panelbg", true, 0, "v131 draw the black sub-panel background strip");
    XN_DV("caster_panelbg_xl");
    caster_panelbg_xl = Dvar_RegisterInt("caster_panelbg_xl", 40, -200, 2000, 0, "v131 panel bg allies x (render px)");
    XN_DV("caster_panelbg_xr");
    caster_panelbg_xr = Dvar_RegisterInt("caster_panelbg_xr", 1240, -200, 2000, 0, "v131 panel bg axis right edge (render px)");
    XN_DV("caster_panelbg_y");
    caster_panelbg_y = Dvar_RegisterInt("caster_panelbg_y", 420, 0, 2000, 0, "v131 panel bg row0 top (render px)");
    XN_DV("caster_panelbg_dy");
    caster_panelbg_dy = Dvar_RegisterInt("caster_panelbg_dy", 27, 1, 200, 0, "v131 panel bg row pitch");
    XN_DV("caster_panelbg_w");
    caster_panelbg_w = Dvar_RegisterInt("caster_panelbg_w", 300, 10, 1400, 0, "v131 panel bg width px -- extend the table row here");
    XN_DV("caster_panelbg_h");
    caster_panelbg_h = Dvar_RegisterInt("caster_panelbg_h", 20, 2, 100, 0, "v131 panel bg height px");
    XN_DV("caster_panelbg_alpha");
    caster_panelbg_alpha = Dvar_RegisterInt("caster_panelbg_alpha", 50, 0, 100, 0, "v131 panel bg opacity percent (black)");
    XN_DV("caster_hdr");
    caster_hdr = Dvar_RegisterBool("caster_hdr", true, 0, "v132 draw the team header (score HUD)");
    XN_DV("caster_hdr_xl");
    caster_hdr_xl = Dvar_RegisterInt("caster_hdr_xl", 40, -200, 2000, 0, "v132 header allies bar x (render px)");
    XN_DV("caster_hdr_xr");
    caster_hdr_xr = Dvar_RegisterInt("caster_hdr_xr", 1240, -200, 2000, 0, "v132 header axis bar right edge (render px)");
    XN_DV("caster_hdr_y");
    caster_hdr_y = Dvar_RegisterInt("caster_hdr_y", 190, 0, 2000, 0, "v132 header bar y (render px)");
    XN_DV("caster_hdr_w");
    caster_hdr_w = Dvar_RegisterInt("caster_hdr_w", 300, 10, 1400, 0, "v132 header bar width (render px)");
    XN_DV("caster_hdr_h");
    caster_hdr_h = Dvar_RegisterInt("caster_hdr_h", 26, 2, 120, 0, "v132 header bar height (render px)");
    XN_DV("caster_hdr_logo");
    caster_hdr_logo = Dvar_RegisterInt("caster_hdr_logo", 22, 2, 200, 0, "v132 header logo square size (render px)");
    XN_DV("caster_hdr_name_xl");
    caster_hdr_name_xl = Dvar_RegisterInt("caster_hdr_name_xl", 120, -200, 2000, 0, "v132 header allies name x (text space)");
    XN_DV("caster_hdr_name_xr");
    caster_hdr_name_xr = Dvar_RegisterInt("caster_hdr_name_xr", 820, -200, 2000, 0, "v132 header axis name x (text space)");
    XN_DV("caster_hdr_score_xl");
    caster_hdr_score_xl = Dvar_RegisterInt("caster_hdr_score_xl", 70, -200, 2000, 0, "v132 header allies score x (text space)");
    XN_DV("caster_hdr_score_xr");
    caster_hdr_score_xr = Dvar_RegisterInt("caster_hdr_score_xr", 1000, -200, 2000, 0, "v132 header axis score x (text space)");
    XN_DV("caster_hdr_ty");
    caster_hdr_ty = Dvar_RegisterInt("caster_hdr_ty", 195, 0, 2000, 0, "v132 header text y (text space)");
    XN_DV("caster_hdr_tscale");
    caster_hdr_tscale = Dvar_RegisterInt("caster_hdr_tscale", 130, 25, 300, 0, "v132 header text scale percent");
    XN_DV("caster_hdr_font");
    caster_hdr_font = Dvar_RegisterInt("caster_hdr_font", 5, 0, 6, 0, "v132 team-name font: 0 console 1 small 2 normal 3 bold 4 objective 5 big 6 extrabig");

#if !XN_DEFER_STRINGS
    XN_DV("caster_weap");
    Dvar_RegisterString("caster_weap", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, loadout-primary token per row (empty = no player)");
    XN_DV("caster_equip");
    Dvar_RegisterString("caster_equip", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, lethal/tactical per row (e.g. Frag/Flash)");
    XN_DV("caster_rk");
    Dvar_RegisterString("caster_rk", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, round kills per row; trailing '!' = green +1 flash");
    XN_DV("caster_dead");
    Dvar_RegisterString("caster_dead", "", DVAR_FLAG_NONE,
        "v130: 10 pipe fields, '1' = occupied-but-dead row (death graphic slot)");
    XN_DV("caster_death_img");
    Dvar_RegisterString("caster_death_img", "hud_status_dead", DVAR_FLAG_NONE,
        "v130: material name for the death graphic drawn over a dead row");
    XN_DV("caster_icon_frag");
    Dvar_RegisterString("caster_icon_frag", "hud_frag_grenade", DVAR_FLAG_NONE,
        "v130: material for the lethal (frag) equipment icon");
    XN_DV("caster_icon_flash");
    Dvar_RegisterString("caster_icon_flash", "hud_flash_grenade", DVAR_FLAG_NONE,
        "v130: material for the flash tactical equipment icon");
    XN_DV("caster_icon_smoke");
    Dvar_RegisterString("caster_icon_smoke", "hud_smoke_grenade", DVAR_FLAG_NONE,
        "v130: material for the smoke tactical equipment icon");
    XN_DV("caster_t1_logo");
    Dvar_RegisterString("caster_t1_logo", "", DVAR_FLAG_NONE,
        "v132: material name for the allies (team1) header logo");
    XN_DV("caster_t2_logo");
    Dvar_RegisterString("caster_t2_logo", "", DVAR_FLAG_NONE,
        "v132: material name for the axis (team2) header logo");
#endif

#if !XN_DEFER_STRINGS
    XN_DV("caster_imginfo");
    caster_imginfo = Dvar_RegisterString("caster_imginfo", "", DVAR_FLAG_NONE,
        "Image name to probe on screen (dims/format readout); empty = off");
#endif

    // Build marker -- proves this cg.cpp compiled into the running codxe DLL.
    // GSC gates compass_native enablement on this being >= 24.
    XN_DV("cg_fxkill");
    cg_fxkill = Dvar_RegisterInt("cg_fxkill", 0, 0, 9, 0,
        "FX despawn test: 0=auto-cycle, 1=impacts, 2=muzzle flash, 3=tracer");
    XN_DV("compass_hook_v");
    Dvar_RegisterInt("compass_hook_v", 126, 0, 200, 0,
        "Codxe compass hook build marker (v126 -- string dvars registered from Events::OnDvarInit / Com_InitDvars 0x82236990; fixes the Xenia boot hang)");

    XN_CP(14, "install UI_SafeTranslateString");
    UI_SafeTranslateString_Detour = Detour(UI_SafeTranslateString, UI_SafeTranslateString_Hook);
    UI_SafeTranslateString_Detour.Install();

#if !XN_DEFER_STRINGS
    XN_DV("cg_scoreboardLabel_Score");
    cg_scoreboardLabel_Score = Dvar_RegisterString("cg_scoreboardLabel_Score", "", DVAR_FLAG_NONE,
                                                   "Override label for 'Score' column on scoreboard");
#endif

#if !XN_DEFER_STRINGS
    XN_DV("cg_scoreboardLabel_Kills");
    cg_scoreboardLabel_Kills = Dvar_RegisterString("cg_scoreboardLabel_Kills", "", DVAR_FLAG_NONE,
                                                   "Override label for 'Kills' column on scoreboard");
#endif

#if !XN_DEFER_STRINGS
    XN_DV("cg_scoreboardLabel_Assists");
    cg_scoreboardLabel_Assists = Dvar_RegisterString("cg_scoreboardLabel_Assists", "", DVAR_FLAG_NONE,
                                                     "Override label for 'Assists' column on scoreboard");
#endif

#if !XN_DEFER_STRINGS
    XN_DV("cg_scoreboardLabel_Deaths");
    cg_scoreboardLabel_Deaths = Dvar_RegisterString("cg_scoreboardLabel_Deaths", "", DVAR_FLAG_NONE,
                                                    "Override label for 'Deaths' column on scoreboard");
#endif

    XN_DV("cg_draw_player_info");
    cg_draw_player_info =
        Dvar_RegisterBool("cg_draw_player_info", false, 0, "Draw player info (origin, viewangles, speed) on screen");

    XN_DV("promod_terminal_exit");
    promod_terminal_exit = Dvar_RegisterBool(
        "promod_terminal_exit", false, 0,
        "Armed by Promod before a terminal exit; recovers a local client left active after server shutdown");

    XN_CP(15, "register OnCG_DrawActive callback");
    Events::OnCG_DrawActive(
        []()
        {
            XN_RecoverTerminalExit();
            XN_ApplyFinalKillcamFov();   // v194: cg_fovscale 1.05 during round-win killcam
            XN_CasterAnnounce();          // announcer audio -> caster client (snd_playLocal)
            ConLog_DumpLastError();
            XN_KF_LazyArmFxHooks();
            XN_KF_LazyArmObituary();
            LogActiveFxEffects();
            FxKillPass();
            ApplyMuzzleFlashState();
            ApplyGunSmokeState();
            ApplySteadyAdsState();
            ApplyDropScopeState();
            DrawDropScopeDiag();
            ApplyProModWeaponsState();
            ApplySniperAdsState();
            ApplyNoEnemyCrosshairState();
            ApplyReticleState();
            DrawReticleDiag();
            DrawProModWeaponsDiag();
            ApplyProModGrenadesState();
            HideViewModelState();
            ApplyClassMenuHudHide();
            DrawSpecCompassDiag();
            PublishCasterBounds();

            if (cg_draw_player_info->current.enabled)
            {
                CG_DrawPlayerInfo();
            }

            // v49: publish the followed client slot for GSC.
            if (caster_followed != nullptr)
            {
                int slot = -1;
                const int cgB = static_cast<int>(*reinterpret_cast<volatile uint32_t *>(0x823F28A0u));
                if (cgB != 0)
                {
                    const int snapO = *reinterpret_cast<volatile int *>(cgB + 0x24);
                    if (snapO != 0)
                    {
                        const int ciO = *reinterpret_cast<volatile int *>(snapO + 0xec);
                        if (ciO >= 0 && ciO <= 63)
                            slot = ciO;
                    }
                }
                caster_followed->current.integer = slot;
            }

            // v58: on-screen image-spec readout for the rounded-bar
            // donor hunt. Xenia mounts game:\ read-only (imagedump
            // writes all fail), but the replacement only needs the
            // donor's dims + DXT format -- and the engine knows those.
            // Set caster_imginfo to an image name; specs draw at 10,170
            // until cleared. Same DB lookup image_loader keys on, so a
            // FOUND here means Image_Replace would match that name.
            {
                const char *probeName = Dvar_GetString("caster_imginfo");
                if (probeName != nullptr && probeName[0] != '\0')
                {
                    char info[160];
                    XAssetEntryPoolEntry *ae = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, probeName);
                    if (ae == nullptr)
                    {
                        sprintf_s(info, sizeof(info), "IMG %s: NOT FOUND", probeName);
                    }
                    else
                    {
                        GfxImage *img = ae->entry.asset.header.image;
                        const char *fmt = "null-basemap";
                        int rawFmt = -1;
                        if (img->texture.basemap != nullptr)
                        {
                            rawFmt = static_cast<int>(img->texture.basemap->Format.DataFormat);
                            if (rawFmt == static_cast<int>(GPUTEXTUREFORMAT_DXT1))
                                fmt = "DXT1";
                            else if (rawFmt == static_cast<int>(GPUTEXTUREFORMAT_DXT2_3))
                                fmt = "DXT3";
                            else if (rawFmt == static_cast<int>(GPUTEXTUREFORMAT_DXT4_5))
                                fmt = "DXT5";
                            else if (rawFmt == static_cast<int>(GPUTEXTUREFORMAT_DXN))
                                fmt = "DXN";
                            else
                                fmt = "other";
                        }
                        // v59: mat flag = a MATERIAL with this exact name
                        // strict-resolves (what GSC precacheShader/setShader
                        // needs; the image existing is not enough).
                        const int matOk = (ResolveMaterialStrict(probeName) != 0) ? 1 : 0;
                        sprintf_s(info, sizeof(info), "IMG %s: w=%d h=%d %s(%d) map=%d strm=%d mat=%d",
                                  probeName, static_cast<int>(img->width), static_cast<int>(img->height),
                                  fmt, rawFmt, static_cast<int>(img->mapType),
                                  img->streaming ? 1 : 0, matOk);
                    }
                    static Font_s *probeFont = R_RegisterFont("fonts/consoleFont");
                    static const float probeCol[4] = {0.3f, 1.0f, 1.0f, 1.0f};
                    R_AddCmdDrawText(info, 160, probeFont, 10.f, 170.f, 1.0f, 1.0f, 0.0f, probeCol, 0);
                }
            }

            // v46: material-cache refresh tick, see comment at
            // s_mapMatHandle. 240 frames ~= 4s at 60fps.
            {
                ++s_frameCounter; // v47
                static unsigned int s_matRefreshFrames = 0;
                if (++s_matRefreshFrames >= 240)
                {
                    s_matRefreshFrames = 0;
                    s_mapMatHandle = 0;
                    s_mapMatLastName[0] = '\0';
                    s_whiteMat = 0;
                    s_arrowMat = 0;
                    s_pingMat = 0;
                    s_playerArrowMat = -2;
                    s_statFont = nullptr;   // v51
                    s_statFontIdx = -1;
                    s_panelFont = nullptr;  // v130: sub-panel font, same staleness
                    s_panelFontIdx = -1;
                    s_hdrFont = nullptr;    // v132: header font, same staleness
                    s_hdrFontIdx = -1;
                    s_deathMat = 0;         // v130: death graphic, same staleness
                    for (int _e = 0; _e < 3; ++_e)
                        s_equipIcons[_e].mat = 0; // v130: equip icons, same staleness
                    s_barBodyMat = 0;   // v61: bar materials, same staleness
                    s_capMat = 0;       // v65: cap material, same staleness
                    s_gradMat = 0;      // v67: class-menu gradient material
                }
            }

            // v45: caster stat columns (gated inside on caster_stats
            // non-empty + no engine menu open). v130: standalone K/D columns
            // are OFF by default -- K/D now lives in the sub-panel. Set
            // caster_stats_legacy 1 to restore the old two-column table.
            if (caster_stats_legacy != nullptr && caster_stats_legacy->current.enabled)
                DrawCasterStats();
            // v130: CoD2-style sub-panel (K/D + weapon + round kills + equip).
            DrawCasterPanel();
            DrawCasterTeamHeaderText(); // v132: team name + score
            // v71: panels now draw BEHIND the text from the header-cap
            // blit (R_DrawStretchPic_Hook). This OnCG path is the on-top
            // fallback, used only when classmenu_behind is off.
            if (classmenu_behind == nullptr || !classmenu_behind->current.enabled)
                DrawClassMenuPanels();
            // v81: native select-button glyph probe (command-add text, like the
            // stat columns); self-gated on classmenu_glyph + classmenu_panels.
            DrawClassMenuSelGlyph();
            DrawClassTableNames();   // v90: table names (zero GSC slots)
            // v61: DrawCasterBars() MOVED to the R_DrawStretchPic detour.
            // Calling R_DrawStretchPic_fn from this frame tick is the
            // wrong render phase (broke the caster compass on-box, v60).
            // R_AddCmdDrawText (stats above) is command-add and stays.
        });

    XN_CP(99, "ctor done");
}

cg::~cg()
{
    Menus_OpenByName_Detour.Remove();
    UI_DrawBuildNumber_Detour.Remove();
    R_DrawStretchPic_Detour.Remove();
    R_AddCmdDrawText_Detour.Remove();
    SCR_DrawSmallStringExt_Detour.Remove();
    UI_SafeTranslateString_Detour.Remove();
    BG_CalculateWeaponPosition_IdleAngles_Detour.Remove();
    BG_CalculateView_IdleAngles_Detour.Remove();

    // Restore any muzzle-FX handles we zeroed so the weapon defs are clean.
    if (s_muzzleApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;

        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            const unsigned int wd = defs[i];
            if (wd == 0)
                continue;

            for (unsigned int f = 0; f < MUZZLE_FX_FIELD_COUNT; ++f)
            {
                if (!s_savedMuzzleFxValid[i][f])
                    continue;

                *reinterpret_cast<volatile unsigned int *>(wd + s_muzzleFxOffsets[f]) = s_savedMuzzleFx[i][f];
            }
        }
    }

    // Restore any gun-smoke (0x6a8) handles we zeroed so the weapon defs are clean.
    if (s_gunSmokeApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;

        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedGunSmokeValid[i])
                continue;

            const unsigned int wd = defs[i];
            if (wd != 0)
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_VIEWEFFECT_6A8) = s_savedGunSmoke[i];
        }
    }

    // Restore any ADS bob fields we zeroed so the weapon defs are clean.
    if (s_steadyAdsApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;

        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedAdsBobValid[i])
                continue;

            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSBOBFACTOR)   = s_savedAdsBobFactor[i];
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ADSVIEWBOBMULT) = s_savedAdsViewBobMult[i];
            }
        }
    }

    if (s_promodWeaponsApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;
        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedPMWValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                const SavedProModWeap &s = s_savedPMW[i];
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DAMAGE)         = s.damage;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MINDAMAGE)      = s.minDamage;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_PLAYERDAMAGE)   = s.playerDamage;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MAXDMGRANGE)    = s.maxRange;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_MINDMGRANGE)    = s.minRange;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 1*4) = s.locHelmet;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 2*4) = s.locHead;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 3*4) = s.locNeck;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 4*4) = s.locTorsoU;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_LOC_BASE + 5*4) = s.locTorsoL;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_FIRETIME)       = s.fireTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERTIME)  = s.rechamberTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_RECHAMBERBOLT)  = s.rechamberBoltTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSIN)     = s.adsTransInTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_ADSTRANSOUT)    = s.adsTransOutTime;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMIN)    = s.hipStandMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMIN)   = s.hipDuckedMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMIN)    = s.hipProneMin;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPSTANDMAX)    = s.hipStandMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDMAX)   = s.hipDuckedMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEMAX)    = s.hipProneMax;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDECAYRATE)   = s.hipDecayRate;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPFIREADD)     = s.hipFireAdd;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPDUCKEDDECAY) = s.hipDuckedDecay;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPPRONEDECAY)  = s.hipProneDecay;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_MELEECHARGE)    = s.meleeChargeDelay;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_DROPTIME)       = s.dropTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_QUICKDROP)      = s.quickDropTime;
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_EMPTYDROP)      = s.emptyDropTime;
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_HIPIDLE)        = s.hipIdleAmount;
            }
        }
    }

    if (s_promodNadesApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;
        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedNadeValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_INNER) = s_savedExplInner[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_EXPL_OUTER) = s_savedExplOuter[i];
                *reinterpret_cast<volatile int *>(wd + WEAPONDEF_COOKOFFHOLD) = s_savedCook[i];
                *reinterpret_cast<volatile int *>(wd + WEAPONDEF_FUSETIME)    = s_savedFuse[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND)     = s_savedRelSnd[i];
                *reinterpret_cast<volatile unsigned int *>(wd + WEAPONDEF_RELOADSOUND + 4) = s_savedRelSndPlayer[i];
            }
        }
    }

    if (s_xhairApplied)
    {
        unsigned int count = *reinterpret_cast<volatile unsigned int *>(BG_NUMWEAPONS_ADDR);
        if (count > MAX_TRACKED_WEAPONS - 1)
            count = MAX_TRACKED_WEAPONS - 1;
        unsigned int *const defs = reinterpret_cast<unsigned int *>(BG_WEAPONDEFS_ARRAY);
        for (unsigned int i = 1; i <= count; ++i)
        {
            if (!s_savedXhairValid[i])
                continue;
            const unsigned int wd = defs[i];
            if (wd != 0)
            {
                *reinterpret_cast<volatile float *>(wd + WEAPONDEF_ENEMYXHAIR) = s_savedEnemyXhair[i];
                *reinterpret_cast<volatile int   *>(wd + WEAPONDEF_XHAIRCOLOR) = s_savedXhairColor[i];
            }
        }
    }
}
} // namespace mp
} // namespace iw3

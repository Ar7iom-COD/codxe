#pragma once
// promod_cfgs.h  --  DLL-embedded ProMod ruleset configs.
//
// WHY: default_systemlink/default_xboxlive/hardcore_settings/oldschool_settings
// are exec'd through Cmd_ExecFromFastFile_Hook (cmds.cpp), which reads the loose
// file from the mod folder. Under asset-load (image swap) pressure the disk read
// intermittently returns empty; the stock fallback then execs the VANILLA
// fastfile config, so the match boots on stock CoD4 settings until a full
// Xenia restart. Serving these from the DLL removes the disk dependency, so the
// ProMod ruleset always applies regardless of IO pressure.
//
// ASCII-only. Classic escaped string literals (no C++11 raw strings -- the
// Xbox 360 SDK compiler is MSVC 10 / VS2010 and rejects R"(...)"). Content
// mirrors the loose .cfg bytes. Edit rulesets HERE and rebuild; the loose copies
// are no longer authoritative for these four names.

#include <cstring>

namespace iw3
{
namespace mp
{

static const char s_cfg_0[] =
    "set ui_allow_teamchange\t1\n"
    "\n"
    "set cg_hudObjectiveTextScale 0.3\n"
    "set cg_headIconMinScreenRadius 0.025\n"
    "set cg_hudMapFriendlyHeight 15\n"
    "set cg_hudMapFriendlyWidth 15\n"
    "set cg_hudMapPlayerHeight 20\n"
    "set cg_hudMapPlayerWidth 20\n"
    "set cg_hudGrenadeIconMaxRangeFrag 250\n"
    "set cg_weaponHintsCoD1Style 1\n"
    "\n"
    "set scr_game_graceperiod 15\n"
    "set scr_game_allowkillcam 0\n"
    "set scr_game_onlyheadshots 0\n"
    "set scr_game_deathpointloss 0\n"
    "set scr_game_suicidepointloss 0\n"
    "set scr_team_teamkillpointloss 1\n"
    "set scr_game_spectatetype 1\n"
    "set scr_game_perks 0\n"
    "set scr_game_forceuav 0\n"
    "set scr_game_hardpoints 0\n"
    "\n"
    "set scr_hardpoint_allowartillery 0\n"
    "set scr_hardpoint_allowuav 0\n"
    "set scr_hardpoint_allowhelicopter 0\n"
    "\n"
    "set scr_team_fftype 1\n"
    "set scr_team_respawntime 0\n"
    "set scr_team_teamkillspawndelay 20\n"
    "set scr_team_kickteamkillers 0\n"
    "\n"
    "set scr_player_numlives\t0\n"
    "set scr_player_respawndelay 0\n"
    "set scr_player_maxhealth 100\n"
    "set scr_player_suicidespawndelay 0\n"
    "set scr_player_healthregentime 5\n"
    "set scr_player_forcerespawn 1\n"
    "set scr_player_sprinttime 4\n"
    "\n"
    "set scr_hardcore 0\n"
    "set scr_oldschool 1\n"
    "set ui_hud_hardcore 0\n"
    "set ui_hud_obituaries 1\n"
    "set ui_hud_showobjicons 1\n"
    "\n"
    "set scr_sd_scorelimit 9\n"
    "set scr_sd_timelimit 1.75\n"
    "set scr_sd_roundlimit 16\n"
    "set scr_sd_roundswitch 8\n"
    "set scr_sd_numlives 1 \n"
    "set scr_sd_bombtimer 45\n"
    "set scr_sd_planttime 5\n"
    "set scr_sd_defusetime 7\n"
    "set scr_sd_multibomb 0\n"
    "set scr_sd_playerrespawndelay 0\n"
    "set scr_sd_waverespawndelay 0\n"
    "\n"
    "set scr_war_scorelimit 0\n"
    "set scr_war_timelimit 5\n"
    "set scr_war_roundlimit 2\n"
    "set scr_war_roundswitch\t1\n"
    "set scr_war_numlives 0\n"
    "set scr_war_playerrespawndelay 0\n"
    "set scr_war_waverespawndelay 0\n"
    "\n"
    "set scr_dm_numlives 0\n"
    "set scr_dm_playerrespawndelay 0\n"
    "set scr_dm_roundlimit 1\n"
    "set scr_dm_scorelimit 0\n"
    "set scr_dm_timelimit 10\n"
    "set scr_dm_waverespawndelay 0\n"
    "\n"
    "set sv_maxclients 24\n"
    "set party_maxplayers 24\n"
    "set scr_xpscale\t0\n";

static const char s_cfg_1[] =
    "set party_maxplayers 24\n"
    "set ui_allow_teamchange 1\n"
    "set scr_hardcore 0\n"
    "set scr_oldschool 1\n"
    "set scr_xpscale\t0\n"
    "\n"
    "set cg_hudObjectiveTextScale 0.3\n"
    "set cg_headIconMinScreenRadius 0.025\n"
    "set cg_hudMapFriendlyHeight 15\n"
    "set cg_hudMapFriendlyWidth 15\n"
    "set cg_hudMapPlayerHeight 20\n"
    "set cg_hudMapPlayerWidth 20\n"
    "set cg_hudGrenadeIconMaxRangeFrag 250\n"
    "set cg_weaponHintsCoD1Style 1\n"
    "\n"
    "set scr_game_graceperiod 15\n"
    "set scr_game_allowkillcam 0\n"
    "set scr_game_onlyheadshots 0\n"
    "set scr_game_deathpointloss 0\n"
    "set scr_game_suicidepointloss 0\n"
    "set scr_team_teamkillpointloss 1\n"
    "set scr_game_spectatetype 1\n"
    "set scr_game_perks 0\n"
    "set scr_game_forceuav 0\n"
    "set scr_game_hardpoints 0\n"
    "\n"
    "set scr_hardpoint_allowartillery 0\n"
    "set scr_hardpoint_allowuav 0\n"
    "set scr_hardpoint_allowhelicopter 0\n"
    "\n"
    "set scr_team_fftype 1\n"
    "set scr_team_respawntime 0\n"
    "set scr_team_teamkillspawndelay 0\n"
    "set scr_team_kickteamkillers 0\n"
    "\n"
    "set scr_player_numlives\t0\n"
    "set scr_player_respawndelay 0\n"
    "set scr_player_maxhealth 100\n"
    "set scr_player_suicidespawndelay 0\n"
    "set scr_player_healthregentime 5\n"
    "set scr_player_forcerespawn 1\n"
    "set scr_player_sprinttime 4\n"
    "\n"
    "set ui_hud_hardcore 0\n"
    "set ui_hud_obituaries 1\n"
    "set ui_hud_showobjicons 1\n"
    "\n"
    "set scr_sd_scorelimit 9\n"
    "set scr_sd_timelimit 1.75\n"
    "set scr_sd_roundlimit 16\n"
    "set scr_sd_roundswitch 8 \n"
    "set scr_sd_numlives 1 \n"
    "set scr_sd_bombtimer 45\n"
    "set scr_sd_planttime 5\n"
    "set scr_sd_defusetime 7\n"
    "set scr_sd_multibomb 0\n"
    "set scr_sd_playerrespawndelay 0\n"
    "set scr_sd_waverespawndelay 0\n"
    "\n"
    "set scr_war_scorelimit 0\n"
    "set scr_war_timelimit 5\n"
    "set scr_war_roundlimit 2\n"
    "set scr_war_roundswitch\t1\n"
    "set scr_war_numlives 0\n"
    "set scr_war_playerrespawndelay 0\n"
    "set scr_war_waverespawndelay 0\n"
    "\n"
    "set scr_dm_numlives 0\n"
    "set scr_dm_playerrespawndelay 0\n"
    "set scr_dm_roundlimit 1\n"
    "set scr_dm_scorelimit 0\n"
    "set scr_dm_timelimit 10\n"
    "set scr_dm_waverespawndelay 0\n";

static const char s_cfg_2[] =
    "set scr_hardcore \t\t\t\t1\n"
    "\n"
    "set scr_team_fftype \t\t\t1\n"
    "set scr_player_maxhealth \t\t30\n"
    "set scr_player_healthregentime \t0\n"
    "set scr_player_respawndelay \t10\n"
    "set scr_game_allowkillcam \t\t0\n"
    "set scr_game_forceuav\t\t\t0\n"
    "\n"
    "// Practice mode auto-selects Search and Destroy.\n"
    "// This cfg runs the moment Practice (hardcore) is enabled in the lobby,\n"
    "// before the map launches, so forcing the gametype here makes every\n"
    "// Practice session load SD. ui_gametype drives the lobby launch pick;\n"
    "// g_gametype is set as a backup.\n"
    "set ui_gametype \t\t\t\tsd\n"
    "set g_gametype \t\t\t\t\tsd\n";

static const char s_cfg_3[] =
    "// Old School mode repurposed as a ProMod ruleset preset.\n"
    "// scr_oldschool stays 1 so the lobby toggle reads ON, but the mod forces\n"
    "// level.oldschool = 0 in _globallogic (line 60), so no vanilla old-school\n"
    "// mechanics run (no 200hp, no ground-weapon pickups, no skip-class-menu).\n"
    "// This cfg applies the ProMod competitive ruleset instead.\n"
    "set scr_oldschool\t\t\t\t1\n"
    "\n"
    "// health: normal 100 (no more 200). Mod also forces 100 at match init\n"
    "// for non-hardcore, this keeps it correct pre-spawn too.\n"
    "set scr_player_maxhealth\t\t\t100\n"
    "set scr_player_healthregentime\t5\n"
    "set scr_player_forcerespawn\t\t1\n"
    "set scr_player_sprinttime\t\t4\n"
    "set scr_player_numlives\t\t\t0\n"
    "set scr_player_respawndelay\t\t0\n"
    "set scr_player_suicidespawndelay 0\n"
    "\n"
    "// no killcam, no perks, no killstreaks / UAV / air support\n"
    "set scr_game_allowkillcam\t\t0\n"
    "set scr_game_perks\t\t\t\t0\n"
    "set scr_game_hardpoints\t\t\t0\n"
    "set scr_game_forceuav\t\t\t0\n"
    "set scr_hardpoint_allowartillery\t0\n"
    "set scr_hardpoint_allowuav\t\t0\n"
    "set scr_hardpoint_allowhelicopter 0\n"
    "\n"
    "// ProMod misc gameplay\n"
    "set scr_game_graceperiod\t\t15\n"
    "set scr_game_onlyheadshots\t\t0\n"
    "set scr_game_deathpointloss\t\t0\n"
    "set scr_game_suicidepointloss\t0\n"
    "set scr_game_spectatetype\t\t1\n"
    "\n"
    "// full friendly fire (ProMod)\n"
    "set scr_team_fftype\t\t\t\t1\n"
    "set scr_team_teamkillpointloss\t1\n"
    "set scr_team_respawntime\t\t0\n"
    "set scr_team_teamkillspawndelay\t20\n"
    "set scr_team_kickteamkillers\t0\n"
    "\n"
    "// keep hardcore off - this is the normal-health ProMod preset\n"
    "set scr_hardcore\t\t\t\t0\n"
    "set ui_hud_hardcore\t\t\t\t0\n"
    "set ui_hud_obituaries\t\t\t1\n"
    "set ui_hud_showobjicons\t\t\t1\n";

struct PromodEmbeddedCfg
{
    const char *name;
    const char *text;
};

static const PromodEmbeddedCfg s_promod_cfgs[] = {
    { "default_systemlink.cfg", s_cfg_0 },
    { "default_xboxlive.cfg", s_cfg_1 },
    { "hardcore_settings.cfg", s_cfg_2 },
    { "oldschool_settings.cfg", s_cfg_3 },
};

// Case-insensitive basename compare. Returns embedded text for one of the four
// hardcoded ProMod configs, or nullptr if 'filename' is not one of them.
inline const char *Promod_GetEmbeddedCfg(const char *filename)
{
    if (!filename)
        return nullptr;

    // Strip any leading path so "foo\default_xboxlive.cfg" still matches.
    const char *base = filename;
    for (const char *p = filename; *p; ++p)
    {
        if (*p == '\\' || *p == '/')
            base = p + 1;
    }

    for (int i = 0; i < (int)(sizeof(s_promod_cfgs) / sizeof(s_promod_cfgs[0])); ++i)
    {
        if (_stricmp(base, s_promod_cfgs[i].name) == 0)
            return s_promod_cfgs[i].text;
    }
    return nullptr;
}

} // namespace mp
} // namespace iw3

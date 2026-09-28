/**
 * Load Singleplayer maps in Multiplayer.
 *  Inspiration
 * https://github.com/xoxor4d/iw3xo-dev/blob/4eeba0bf63fbf991f44be6eae105ea9e60df0c3f/src/components/modules/_map.cpp
 */

#include "pch.h"
#include "mpsp.h"
#include "image_loader.h"
#include "unordered_map"

namespace iw3
{
namespace mp
{
bool mpsp::is_sp_map = false;

namespace FS
{

/*
 * Normalizes a file path by replacing forward slashes with backslashes,
 * removing duplicate backslashes, and trimming trailing backslashes (except for root paths).
 */
std::string NormalizePath(const std::string &path)
{
    std::string result = path;
    std::replace(result.begin(), result.end(), '/', '\\');

    size_t pos = 0;
    while ((pos = result.find("\\\\", pos)) != std::string::npos)
    {
        result.erase(pos, 1);
    }

    if (!result.empty() && result[result.length() - 1] == '\\')
    {
        size_t root_end = result.find_first_of('\\');
        if (root_end != result.length() - 1)
        {
            result.erase(result.length() - 1);
        }
    }

    return result;
}

bool WriteFile(const std::string &path, const char *data, int size)
{
    const std::string normalized = NormalizePath(path);

    // Create directories if they do not exist
    size_t pos = 0;
    while ((pos = normalized.find('\\', pos)) != std::string::npos)
    {
        std::string dir = normalized.substr(0, pos);
        CreateDirectoryA(dir.c_str(), NULL);
        pos++;
    }

    std::ofstream file(normalized.c_str(), std::ios::binary);
    if (!file.is_open())
    {
        DbgPrint("[IO] Failed to open file for writing: %s\n", normalized.c_str());
        return false;
    }

    file.write(reinterpret_cast<const char *>(data), size);
    return file.good();
}

std::string ReadTextFile(const std::string &path)
{
    const std::string normalized = NormalizePath(path);
    std::ifstream file(normalized, std::ios::binary);
    if (!file)
    {
        DbgPrint("ReadTextFile: Failed to open file: %s\n", normalized.c_str());
        return "";
    }

    // Get file size and pre-allocate string
    file.seekg(0, std::ios::end);
    size_t size = static_cast<size_t>(file.tellg());
    file.seekg(0, std::ios::beg);

    std::string content(size, '\0');
    file.read(&content[0], size);

    return content;
}

std::vector<unsigned char> ReadBinaryFile(const std::string &path)
{
    const std::string normalized = NormalizePath(path);
    std::ifstream file(normalized, std::ios::binary);
    if (!file)
    {
        DbgPrint("[IO] ReadBinaryFile: Failed to open file: %s\n", normalized.c_str());
        return std::vector<unsigned char>();
    }

    // Get file size and pre-allocate vector
    file.seekg(0, std::ios::end);
    size_t size = static_cast<size_t>(file.tellg());
    file.seekg(0, std::ios::beg);

    std::vector<unsigned char> buffer(size);
    file.read(reinterpret_cast<char *>(buffer.data()), size);

    if (!file.good() && !file.eof())
    {
        DbgPrint("[IO] ReadBinaryFile: Error reading file: %s\n", normalized.c_str());
        return std::vector<unsigned char>();
    }

    return buffer;
}

} // namespace FS

namespace Asset
{

std::string get_load_dir()
{
    return "game:\\_codxe\\internal";
}
namespace MapEnts_
{

std::string mapents_buffer;

void override_(MapEnts *asset)
{
    // _load\maps\airplane.d3dbsp.ents
    const std::string filename = Asset::get_load_dir() + "\\" + asset->name + ".ents";
    const std::string buffer = FS::ReadTextFile(filename);

    if (buffer.empty())
    {
        return;
    }

    if (!mapents_buffer.empty())
    {
        mapents_buffer.clear();
    }

    DbgPrint("Overriding map_ents '%s'\n", asset->name);

    mapents_buffer.assign(buffer);

    asset->entityString = const_cast<char *>(mapents_buffer.c_str());
    asset->numEntityChars = mapents_buffer.length();
}

} // namespace MapEnts_

namespace RawFile_
{
std::unordered_map<std::string, std::unique_ptr<std::string>> rawfile_buffers;

void override_(RawFile *asset)
{
    if (!asset || !asset->name || asset->name[0] == '\0')
    {
        return;
    }

    const std::string filename = Asset::get_load_dir() + "\\" + asset->name;
    const std::string buffer = FS::ReadTextFile(filename);

    if (buffer.empty())
    {
        return;
    }

    DbgPrint("Overriding rawfile '%s'\n", asset->name);

    auto itr = rawfile_buffers.find(asset->name);
    if (itr != rawfile_buffers.end())
    {
        rawfile_buffers.erase(itr);
    }
    rawfile_buffers[asset->name] = make_unique<std::string>();
    itr = rawfile_buffers.find(asset->name);
    auto rawfile_buffer = itr->second.get();

    rawfile_buffer->assign(buffer);

    asset->len = rawfile_buffer->length();
    asset->buffer = rawfile_buffer->data();
}
} // namespace RawFile_

} // namespace Asset

bool mpsp::is_sp_mapname(const std::string &name)
{
    static const char *kSpMaps[] = {"ac130",
                                    "aftermath",
                                    "airlift",
                                    "airplane",
                                    "ambush",
                                    "armada",
                                    "blackout",
                                    "bog_a",
                                    "bog_b",
                                    "cargoship",
                                    "coup",
                                    "hunted",
                                    "icbm",
                                    "jeepride",
                                    "killhouse",
                                    "launchfacility_a",
                                    "launchfacility_b",
                                    "scoutsniper",
                                    "simplecredits",
                                    "sniperescape",
                                    "village_assault",
                                    "village_defend"};

    for (size_t i = 0; i < ARRAYSIZE(kSpMaps); ++i)
    {
        if (name == kSpMaps[i])
            return true;
    }

    return false;
}

struct ZoneOverride
{
    std::string name;
    unsigned int delayStreamStart; // = xfile.size - xfile.blockSize[2] + sizeof(XFile)
    int assetCountOverride;
    unsigned int blockSizeOverride[7];
};

// This data was obtained semi-manually by dumping info at different intervals during asset loading
const ZoneOverride ZONE_OVERRIDES[] = {
    {"airlift",
     83609292,
     672,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 149794816,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0, // -+1024 calc
         /* PHYSICAL         */ 0,
     }},
    {"ambush",
     78799549,
     918,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 174501888,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 65000000,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    // Still too large
    // {"armada",
    //  88246690,
    //  876,
    //  {
    //      /* TEMP             */ 0,
    //      /* RUNTIME          */ 0,
    //      /* LARGE_RUNTIME    */ 175124480,
    //      /* PHYSICAL_RUNTIME */ 0,
    //      /* VIRTUAL          */ 0,
    //      /* LARGE            */ 0,
    //      /* PHYSICAL         */ 0,
    //  }},
    {"blackout",
     80876054,
     868,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 174112768,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"bog_a",
     76407093,
     837,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 162222080,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 850344,
     }},
    {"bog_b",
     73772025,
     847,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 0,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"cargoship",
     78836333,
     630,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 97931264,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 56533667,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 364488,
     }},
    {"coup",
     79849985,
     530,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 155185152,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"jeepride",
     77336509,
     586,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 140935168,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"hunted",
     82247981,
     739,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 160907264,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"icbm",
     86973506,
     783,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 168857600,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"killhouse",
     74240661,
     641,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 170491904,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"scoutsniper",
     88016466,
     617,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 173142016,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"sniperescape",
     87072605,
     698,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 169299968,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
    {"village_assault",
     74069735,
     901,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 176791552,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},

    {"village_defend",
     74943765,
     894,
     {
         /* TEMP             */ 0,
         /* RUNTIME          */ 0,
         /* LARGE_RUNTIME    */ 172601344,
         /* PHYSICAL_RUNTIME */ 0,
         /* VIRTUAL          */ 0,
         /* LARGE            */ 0,
         /* PHYSICAL         */ 0,
     }},
};

int g_zoneOverrideIndex = -1;

// IW3 localize asset: { value, name }. Log prints both fields so the
// Xenia log itself confirms the layout on first run.
struct LocalizeEntry_
{
    const char *value;
    const char *name;
};

static const char LOC_OLDSCHOOL_NEW[] = "Promod Live 2.76:";
static const char LOC_HARDCORE_NEW[]  = "Practice Mode:";

static void Localize_Override(XAssetEntry *entry)
{
    LocalizeEntry_ *loc = reinterpret_cast<LocalizeEntry_ *>(entry->asset.header.data);
    if (!loc || !loc->value || !loc->name)
        return;

    // Keys confirmed via xenia.log near-miss pass (values carry a trailing colon).
    if (strcmp(loc->name, "MPUI_OLDSCHOOL_PRE") == 0 || strcmp(loc->name, "MPUI_RULES_OLDSCHOOL") == 0)
    {
        DbgPrint("LOC swap: key=%s old=[%s] new=[%s]\n", loc->name, loc->value, LOC_OLDSCHOOL_NEW);
        loc->value = LOC_OLDSCHOOL_NEW;
    }
    else if (strcmp(loc->name, "MPUI_HARDCORE_PRE") == 0 || strcmp(loc->name, "MPUI_RULES_HARDCORE") == 0)
    {
        DbgPrint("LOC swap: key=%s old=[%s] new=[%s]\n", loc->name, loc->value, LOC_HARDCORE_NEW);
        loc->value = LOC_HARDCORE_NEW;
    }

    // [xenon] TEAM MENU "Spectator" row -> "Shoutcaster". ONLY the singular menu
    // value is swapped (per request); "Spectators" (scoreboard) and "Spectating"
    // (follow-cam overlay) stay native. GSC has no reach here: g_TeamName_Spectator
    // probe confirmed no such engine dvar, and the row is a baked localize entry.
    // Matched by VALUE because the exact 360 key is unconfirmed; the near-miss log
    // below prints every spectator-adjacent key/value for targeted follow-ups
    // (e.g. if we later want the SPECTATING label blanked, its exact key shows up
    // there and blanking it is a one-line swap to "").
    if (strcmp(loc->value, "Spectator") == 0)
    {
        DbgPrint("LOC swap: key=%s old=[%s] new=[Shoutcaster]\n", loc->name, loc->value);
        loc->value = "Shoutcaster";
    }
    // Scoreboard team header: exact key confirmed in xenia.log near-miss pass
    // (CGAME_SPECTATORS = [Spectators]).
    else if (strcmp(loc->name, "CGAME_SPECTATORS") == 0)
    {
        DbgPrint("LOC swap: key=%s old=[%s] new=[Shoutcasters]\n", loc->name, loc->value);
        loc->value = "Shoutcasters";
    }
    else if (strstr(loc->value, "pectat") != nullptr)
    {
        // Log-only: shows the exact key/value of any spectator-adjacent string we
        // did not swap (e.g. "Press [x] to spectate"), for targeted follow-up.
        DbgPrint("LOC near-miss: key=%s value=[%s]\n", loc->name, loc->value);
    }
}

Detour DB_LinkXAssetEntry_Detour;
XAssetEntry *DB_LinkXAssetEntry_Hook(XAssetEntry *newEntry, int allowOverride)
{
    XAsset xasset;
    xasset.type = newEntry->asset.type;
    xasset.header = newEntry->asset.header;

    if (newEntry->asset.type == ASSET_TYPE_LOCALIZE_ENTRY)
        Localize_Override(newEntry);

    // [xenon] Load-time texture theming: replace any linking image that has a
    // matching images/<name>.dds. Image_Replace_OnLink no-ops unless a disk DDS
    // exists for that name, so this only touches themed images. At link time the
    // swap is in place before the menu draws (no flash) and re-applies on every
    // zone load, including returning from a match (no reset).
    if (newEntry->asset.type == ASSET_TYPE_IMAGE)
        Image_Replace_OnLink(newEntry->asset.header.image);

    // [ProMod] Blank worldFlashEffect (WeaponDef + 0x168) so weapons produce no world
    // muzzle flash / wall glow, matching PC ProMod (which ships these files with the
    // field blank). Ghidra: the world-flash handle is precached into a per-client
    // emitter buffer around weapon registration, so it must be nulled on the weaponDef
    // BEFORE that -- a per-frame cg.cpp null is too late. viewFlash (0x164) is read
    // live and stays on cg_no_muzzleflash.
    //
    // The guns are resident in the weapon pool from a fastfile that loads before codxe
    // attaches, so they never re-link through this hook (xenia.log showed only the
    // gametype-precached commons -- radar/frag/etc -- never a gun). So on every weapon
    // link we BOTH null the asset being linked AND sweep the full ProMod set by name
    // via DB_FindXAssetEntry; the first common's link fires well before
    // CG_RegisterWeapons, catching every resident gun. Idempotent -- a weapon already
    // at 0 is skipped, so each logs exactly once.
    if (newEntry->asset.type == ASSET_TYPE_WEAPON)
    {
        // ProMod blanks BOTH muzzle-flash fields on every weapon file:
        //   0x164 viewFlashEffect  -- first-person flash, played live by
        //                             CG_AddViewModelWeapon. NOT gated by fx_enable;
        //                             confirmed (PC test + binary) that no dvar removes
        //                             it -- only blanking the weaponDef field does.
        //   0x168 worldFlashEffect -- third-person flash.
        // Nulled at load time on the resident guns because the per-frame
        // cg_no_muzzleflash null does not reliably land on guns that are resident
        // before codxe attaches. 0x164 is binary-confirmed; 0x168 is 0x164 + 4.
        static const unsigned int kFlashOffsets[2] = { 0x164u, 0x168u };
        static const char *const kFlashLabels[2] = { "view", "world" };

        if (newEntry->asset.header.data != nullptr)
        {
            char *const promodLinkedDef = reinterpret_cast<char *>(newEntry->asset.header.data);
            const char *const promodLinkedName = *reinterpret_cast<const char *const *>(promodLinkedDef);
            for (int promodFi = 0; promodFi < 2; ++promodFi)
            {
                volatile unsigned int *const promodLinkedFx =
                    reinterpret_cast<volatile unsigned int *>(promodLinkedDef + kFlashOffsets[promodFi]);
                if (*promodLinkedFx != 0)
                {
                    DbgPrint("[ProMod] %sFlash null: '%s' (was 0x%08X)\n", kFlashLabels[promodFi],
                             (promodLinkedName != nullptr) ? promodLinkedName : "?", *promodLinkedFx);
                    *promodLinkedFx = 0;
                }
            }
        }

        // Sweep every resident weaponDef by index (BG_WEAPONDEFS_ARRAY), not by
        // name. The old by-name DB_FindXAssetEntry sweep only ever caught the
        // gametype commons (radar/frag) and never a gun, so the guns kept their
        // flash. The index walk is the same one cg.cpp uses every frame and
        // provably reaches every gun. Run here at link time it nulls the field
        // BEFORE CG_RegisterWeapons, which the per-frame null could not.
        // Idempotent: a def already at 0 is skipped, so each gun logs once.
        {
            const unsigned int promodWCount =
                *reinterpret_cast<volatile unsigned int *>(0x85027498u); // BG_NUMWEAPONS
            unsigned int *const promodWDefs =
                reinterpret_cast<unsigned int *>(0x823B9F60u);           // weaponDef* array
            for (unsigned int promodWi = 1; promodWi <= promodWCount; ++promodWi)
            {
                char *const promodWd = reinterpret_cast<char *>(promodWDefs[promodWi]);
                if (promodWd == nullptr)
                    continue;
                const char *const promodWdName =
                    *reinterpret_cast<const char *const *>(promodWd);
                for (int promodFi = 0; promodFi < 2; ++promodFi)
                {
                    volatile unsigned int *const promodWf =
                        reinterpret_cast<volatile unsigned int *>(promodWd + kFlashOffsets[promodFi]);
                    const unsigned int promodOld = *promodWf;
                    if (promodOld != 0)
                    {
                        DbgPrint("[ProMod] %sFlash null idx %u: '%s' (was 0x%08X)\n",
                                 kFlashLabels[promodFi], promodWi,
                                 (promodWdName != nullptr) ? promodWdName : "?", promodOld);
                        *promodWf = 0;
                    }
                }
            }
        }
    }

    // [xenon] NOTE: the open SnD bomb-site case is NOT static map geometry. It is
    // prop_suitcase_bomb attach()ed to the DEFUSER viewmodel tag_inhand by stock
    // _gameobjects::attachUseModel, which fires because defuseObject.useWeapon was set.
    // Fixed in GSC (_bot_utility.gsc bombPlantedFix: removed the defuse useWeapon).
    // Confirmed TU4 GfxWorld offsets banked in case real static-model culling is needed:
    //   gfxWorld = newEntry->asset.header.data (GFXWORLD link, ASSET_TYPE 0x11)
    //   dpvs.smodelCount @ +0x2A8, dpvs.smodelDrawInsts @ +0x2FC
    //   GfxStaticModelDrawInst stride 0x2C: cullDist@+0x00 origin@+0x04 model@+0x20

    if (mpsp::is_sp_map)
    {
        switch (newEntry->asset.type)
        {
        case ASSET_TYPE_MAP_ENTS:
        {
            Asset::MapEnts_::override_(newEntry->asset.header.mapEnts);
            break;
        }
        case ASSET_TYPE_RAWFILE:
        {
            Asset::RawFile_::override_(newEntry->asset.header.rawfile);
            break;
        }
        case ASSET_TYPE_GAMEWORLD_SP:
        {
            newEntry->asset.type = ASSET_TYPE_GAMEWORLD_MP;
            break;
        }
        // Hijack the reference asset ',' mechanism to avoid reaching asset limits.
        case ASSET_TYPE_WEAPON:
        {
            static const std::string weapon_default_reference_name =
                std::string(",") + g_defaultAssetName[ASSET_TYPE_WEAPON];
            DB_SetXAssetName(&xasset, weapon_default_reference_name.c_str());
            break;
        }
        case ASSET_TYPE_FX:
        {
            static const std::string fx_default_reference_name = std::string(",") + g_defaultAssetName[ASSET_TYPE_FX];
            DB_SetXAssetName(&xasset, fx_default_reference_name.c_str());
            break;
        }
        }
    }

    return DB_LinkXAssetEntry_Detour.GetOriginal<DB_LinkXAssetEntry_t>()(newEntry, allowOverride);
}

Detour Com_sprintf_Detour;
int Com_sprintf_Hook(char *dest, unsigned int size, const char *fmt...)
{
    // Do original logic
    va_list va;
    va_start(va, fmt);
    int result = _vsnprintf(dest, size, fmt, va);
    va_end(va);

    if (size > 0)
        dest[size - 1] = '\0';

    // [xenon] Drive the early image pass from the hottest early hook: nulls /
    // replaces boot-resident shell images (logo_cod2) on the earliest frames
    // instead of waiting for the next image link or CG_RegisterGraphics.
    // Single flag test once disarmed.
    Image_EarlyBootPass();

    // Rewrites

    // [mpsp]
    // Com_GetBspFilename has been inlined
    const void *returnAddress = _ReturnAddress();
    if (returnAddress == (void *)0x82203164    // SV_SpawnServer
        || returnAddress == (void *)0x822E7044 // CL_InitCGame
        || returnAddress == (void *)0x822F9EE8 // CG_ParseServerInfo
        // || returnAddress == (void *)0x823283C8 //
        // || returnAddress == (void *)0x823283E8 //

    )
    {
        // "maps/mp/%s.d3dbsp"
        const char *mapname = dest + 8; // skip "maps/mp/"
        const bool isMp = (strncmp(mapname, "mp_", 3) == 0);

        if (!isMp)
        {
            char *dst = dest + 5;       // after "maps/"
            const char *src = dest + 8; // after "maps/mp/"
            memmove(dst, src, strlen(src) + 1);
        }
    }

    // [mpsp]
    if (returnAddress == (void *)0x82265820) // GScr_LoadLevelScript
    {
        // "maps/mp/%s"
        const char *mapname = dest + 8; // skip "maps/mp/"
        const bool isMp = (strncmp(mapname, "mp_", 3) == 0);
        if (!isMp)
        {
            // Rewrite to "maps/%s"
            char *dst = dest + 5;       // after "maps/"
            const char *src = dest + 8; // after "maps/mp/"
            memmove(dst, src, strlen(src) + 1);
        }
    }

    return result;
}

Detour Load_XAssetArrayCustom_Detour;
void Load_XAssetArrayCustom_Stub(int count)
{
    // Load the entire XAsset array
    // This ensures that the stream position is correct even if we are loading less assets later.
    Load_Stream(1, *varXAsset, 8 * count);

    // Override the count if needed AFTER progressing the stream correctly on asset list
    if (g_zoneOverrideIndex != -1)
    {
        count = ZONE_OVERRIDES[g_zoneOverrideIndex].assetCountOverride;
    }

    XAsset *assetArray = *varXAsset;

    // Load each asset's header data
    for (int i = 0; i < count; i++)
    {
        XAsset *asset = &assetArray[i];
        *varXAsset = asset;
        Load_Stream(0, asset, 8);

        *varXAssetHeader = &asset->header;
        Load_XAssetHeader(0);
    }
}

void DB_SkipXFileData(unsigned int bytesToSkip)
{
    // Small scratch buffer so we don't need to allocate huge blocks
    static unsigned char scratch[0x4000];

    while (bytesToSkip > 0)
    {
        unsigned int chunk = bytesToSkip;
        if (chunk > sizeof(scratch))
            chunk = sizeof(scratch);

        // This will decompress `chunk` bytes and advance the zlib stream
        DB_LoadXFileData(scratch, chunk);

        bytesToSkip -= chunk;
    }
}

Detour SV_AddEntitiesVisibleFromPoint_Detour;
void SV_AddEntitiesVisibleFromPoint_Hook(const float *org, int clientNum, snapshotEntityNumbers_t *eNums)
{
    if (mpsp::is_sp_map)
    {
        return;
    }

    SV_AddEntitiesVisibleFromPoint_Detour.GetOriginal<SV_AddEntitiesVisibleFromPoint_t>()(org, clientNum, eNums);
}

/**
 * Tracks if the currently loading fastfile has auth or not.
 */
bool g_isSecure = true;

Detour DB_LoadXFileInternal_Detour;
void DB_LoadXFileInternal_Stub()
{
    DB_ReadXFileStage();
    if (!g_load->outstandingReads)
        Com_Error(ERR_DROP, "Fastfile for zone '%s' is empty.", g_load->filename);
    DB_WaitXFileStage();
    DB_ReadXFileStage();

    mpsp::is_sp_map = mpsp::is_sp_mapname(g_load->filename);

    // [mpsp] Reset any previous override
    g_zoneOverrideIndex = -1;
    for (size_t i = 0; i < ARRAYSIZE(ZONE_OVERRIDES); i++)
    {
        if (ZONE_OVERRIDES[i].name == g_load->filename)
        {
            g_zoneOverrideIndex = i;
            break;
        }
    }

    // Read magic
    char magic[8];
    std::memcpy(magic, g_load->stream.next_in, sizeof(magic));
    g_load->stream.next_in += sizeof(magic);
    g_load->stream.avail_in -= sizeof(magic);

    bool isSecure;

    if (std::memcmp(magic, "IWff0100", sizeof(magic)) == 0)
    {
        isSecure = true;
    }
    else if (std::memcmp(magic, "IWffu100", sizeof(magic)) == 0)
    {
        isSecure = false;
    }
    else
    {
        // Magic is neither the signed nor the unsigned form: treat as bad disc.
        R_ShowDirtyDiscError();
        return;
    }

    std::uint32_t fileVersion = 0;
    std::memcpy(&fileVersion, g_load->stream.next_in, sizeof(fileVersion));
    g_load->stream.next_in += sizeof(fileVersion);
    g_load->stream.avail_in -= sizeof(fileVersion);

    const std::uint32_t expectedFastfileVersion = 1;

    if (fileVersion != expectedFastfileVersion)
    {
        if (fileVersion < expectedFastfileVersion)
        {
            Com_Error(ERR_DROP, "Fastfile for zone '%s' is out of date (version %u, expecting %u)", g_load->filename,
                      fileVersion, expectedFastfileVersion);
        }
        else
        {
            Com_Error(ERR_DROP, "Fastfile for zone '%s' is newer than client executable (version %u, expecting %u)",
                      g_load->filename, fileVersion, expectedFastfileVersion);
        }
    }

    int err;
    if (isSecure)
    {
        g_isSecure = true;
        err = DB_AuthLoad_InflateInit(&g_load->stream, isSecure, g_load->filename);
    }
    else
    {
        g_isSecure = false;
        err = inflateInit2_(&g_load->stream, 15, "1.1.4", sizeof(z_stream_s));
    }

    if (err != 0)
    {
        R_ShowDirtyDiscError();
        return;
    }

    XFile xfile;
    DB_LoadXFileData(reinterpret_cast<unsigned char *>(&xfile), sizeof(XFile));

    // Handles the loading bar during map load
    if (*g_trackLoadProgress)
    {
        int fileSize = GetFileSize(g_load->f, 0);
        if (xfile.externalSize + fileSize >= 0x100000)
        {
            *g_totalSize = (fileSize + 0x3FFFF) / 0x40000 - *g_loadedSize;
            *g_loadedSize = 0;
            *g_totalExternalBytes = xfile.externalSize - *g_loadedExternalBytes;
            *g_loadedExternalBytes = 0;
        }
    }

    // [mpsp] Override blocksize if we have any
    if (g_zoneOverrideIndex != -1)
    {
        for (int i = 0; i < MAX_XFILE_COUNT; i++)
        {
            const int blockSizeOverride = ZONE_OVERRIDES[g_zoneOverrideIndex].blockSizeOverride[i];
            if (blockSizeOverride)
                xfile.blockSize[i] = blockSizeOverride;
        }
    }

    DB_AllocXBlocks(xfile.blockSize, g_load->filename, g_load->blocks, g_load->allocType);
    DB_InitStreams(g_load->blocks);
    Load_XAssetListCustom();
    DB_PushStreamPos(4);

    if ((*varXAssetList)->assets)
    {
        const int assetCount = (*varXAssetList)->assetCount;

        unsigned int alignedPos = (reinterpret_cast<std::uintptr_t>(*g_streamPos) + 3u) & ~std::uintptr_t(3u);
        *g_streamPos = reinterpret_cast<std::uint8_t *>(alignedPos);
        *varXAsset = reinterpret_cast<XAsset *>(*g_streamPos);
        (*varXAssetList)->assets = *varXAsset;
        Load_XAssetArrayCustom(assetCount);
    }

    DB_PopStreamPos();
    --*g_loadingAssets;

    // [mpsp]
    // Skipforward the stream so the delay load stream is loaded from the correct offset
    if (g_zoneOverrideIndex != -1)
    {
        const int delayStreamStart = ZONE_OVERRIDES[g_zoneOverrideIndex].delayStreamStart;
        DB_SkipXFileData(delayStreamStart - g_load->stream.total_out);
    }

    Load_DelayStream();
    Com_Printf(CON_CHANNEL_FILES, "Loaded zone '%s'\n", g_load->filename);
    *g_anyFastFileLoaded = 1;
    DB_CancelLoadXFile();
}

Detour DB_AuthLoad_Inflate_Detour;
int DB_AuthLoad_Inflate_Hook(z_stream_s *stream, int flush)
{
    if (g_isSecure)
    {
        return DB_AuthLoad_Inflate_Detour.GetOriginal<DB_AuthLoad_Inflate_t>()(stream, flush);
    }
    else
    {
        return inflate(stream, 2);
    }
}

void DB_ReallocXAssetPool(XAssetType type, unsigned int newSize)
{
    void *pool_entry = malloc(newSize * DB_GetXAssetTypeSize(type));
    DB_XAssetPool[type] = pool_entry;
    g_poolSize[type] = newSize;
}

mpsp::mpsp()
{

    // BSP resolving
    Com_sprintf_Detour = Detour(Com_sprintf, Com_sprintf_Hook);
    Com_sprintf_Detour.Install();

    // Rewritten to support loading unsigned zones and other patches
    DB_LoadXFileInternal_Detour = Detour(DB_LoadXFileInternal, DB_LoadXFileInternal_Stub);
    DB_LoadXFileInternal_Detour.Install();

    DB_AuthLoad_Inflate_Detour = Detour(DB_AuthLoad_Inflate, DB_AuthLoad_Inflate_Hook);
    DB_AuthLoad_Inflate_Detour.Install();

    // Rewrite some assets before linking
    DB_LinkXAssetEntry_Detour = Detour(DB_LinkXAssetEntry, DB_LinkXAssetEntry_Hook);
    DB_LinkXAssetEntry_Detour.Install();

    Load_XAssetArrayCustom_Detour = Detour(Load_XAssetArrayCustom, Load_XAssetArrayCustom_Stub);
    Load_XAssetArrayCustom_Detour.Install();

    // Without this it crashes when knifing the game world? TODO: investigate a less invasive patch
    // This prevents players from seeing other players.
    SV_AddEntitiesVisibleFromPoint_Detour = Detour(SV_AddEntitiesVisibleFromPoint, SV_AddEntitiesVisibleFromPoint_Hook);
    SV_AddEntitiesVisibleFromPoint_Detour.Install();
}

mpsp::~mpsp()
{
    Com_sprintf_Detour.Remove();

    DB_LoadXFileInternal_Detour.Remove();

    DB_AuthLoad_Inflate_Detour.Remove();

    DB_LinkXAssetEntry_Detour.Remove();

    Load_XAssetArrayCustom_Detour.Remove();

    SV_AddEntitiesVisibleFromPoint_Detour.Remove();
}

} // namespace mp
} // namespace iw3

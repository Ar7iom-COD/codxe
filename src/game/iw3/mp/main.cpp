#include "pch.h"
#include "components/cg.h"
#include "components/cj_tas.h"
#include "components/clipmap.h"
#include "components/console.h"
#include "components/cmds.h"
#include "components/events.h"
#include "components/g_scr_main.h"
#include "components/gsc_client_fields.h"
#include "components/gsc_functions.h"
#include "components/gsc_hud_elem.h"
#include "components/gsc_methods.h"
#include "components/image_loader.h"
#include "components/mpsp.h"
#include "components/pm.h"
#include "components/scr_parser.h"
#include "components/sv_bots.h"
#include "common/config.h"
#include "main.h"

// Structure to hold data for the active keyboard request
struct KeyboardRequest
{
    wchar_t *resultText;
    XOVERLAPPED overlapped;
    std::function<void(bool, const wchar_t *)> callback;
    DWORD maxLength;
    bool isActive;

    KeyboardRequest() : resultText(nullptr), callback(nullptr), maxLength(0), isActive(false)
    {
        ZeroMemory(&overlapped, sizeof(XOVERLAPPED));
    }

    ~KeyboardRequest()
    {
        if (resultText)
        {
            delete[] resultText;
            resultText = nullptr;
        }
    }
};

// Global singleton for the keyboard request
static KeyboardRequest g_keyboardRequest;

// Function to show keyboard UI without blocking
bool ShowKeyboardAsync(DWORD dwUserIndex, const wchar_t *defaultText, const wchar_t *titleText,
                       const wchar_t *descriptionText, DWORD maxTextLength, DWORD keyboardType,
                       std::function<void(bool, const wchar_t *)> callback)
{
    // If there's already an active keyboard request, don't allow another one
    if (g_keyboardRequest.isActive)
    {
        DbgPrint("Keyboard UI is already active, ignoring request\n");
        return false;
    }

    // Clean up any previous request
    if (g_keyboardRequest.resultText)
    {
        delete[] g_keyboardRequest.resultText;
        g_keyboardRequest.resultText = nullptr;
    }

    // Allocate new result text buffer (add 1 for null terminator)
    DWORD bufferSize = maxTextLength + 1;
    g_keyboardRequest.resultText = new wchar_t[bufferSize];
    ZeroMemory(g_keyboardRequest.resultText, bufferSize * sizeof(wchar_t));
    g_keyboardRequest.maxLength = bufferSize;
    g_keyboardRequest.callback = callback;

    // Zero out the overlapped structure
    ZeroMemory(&g_keyboardRequest.overlapped, sizeof(XOVERLAPPED));

    // Set up the keyboard UI with overlapped to make it non-blocking
    HRESULT hr = XShowKeyboardUI(dwUserIndex, keyboardType, defaultText, titleText, descriptionText,
                                 g_keyboardRequest.resultText, bufferSize, &g_keyboardRequest.overlapped);

    if (FAILED(hr))
    {
        // Handle error
        DbgPrint("Failed to show keyboard UI: 0x%08X\n", hr);
        delete[] g_keyboardRequest.resultText;
        g_keyboardRequest.resultText = nullptr;
        return false;
    }

    // Mark as active
    g_keyboardRequest.isActive = true;
    DbgPrint("Keyboard UI requested, continuing with game loop...\n");
    return true;
}

// Function to call in your game loop to check for keyboard completion
void CheckKeyboardCompletion()
{
    // If no active keyboard request, nothing to do
    if (!g_keyboardRequest.isActive)
    {
        return;
    }

    // Check if the operation has completed
    if (XHasOverlappedIoCompleted(&g_keyboardRequest.overlapped))
    {
        DWORD result;
        XGetOverlappedResult(&g_keyboardRequest.overlapped, &result, TRUE);

        DbgPrint("Keyboard operation completed with result: 0x%08X\n", result);

        // Operation completed
        bool success = (result == ERROR_SUCCESS);

        // Call the user callback with the result
        if (g_keyboardRequest.callback)
        {
            if (success)
            {
                DbgPrint("Keyboard text entry successful\n");
                g_keyboardRequest.callback(true, g_keyboardRequest.resultText);
            }
            else
            {
                DbgPrint("Keyboard operation failed or canceled\n");
                g_keyboardRequest.callback(false, nullptr);
            }
        }

        // Clean up
        delete[] g_keyboardRequest.resultText;
        g_keyboardRequest.resultText = nullptr;
        g_keyboardRequest.isActive = false;
    }
    // If not completed, we'll check again next frame
}

namespace iw3
{
namespace mp
{
void Cmd_cmdinput_f()
{
    bool success = ShowKeyboardAsync(0,                // First controller
                                     L"",              // Default text
                                     L"Enter command", // Title
                                     L"",              // Description
                                     256,              // Max length
                                     VKBD_DEFAULT,     // Keyboard type
                                     [](bool success, const wchar_t *text)
                                     {
                                         if (success && text)
                                         {
                                             // Get the required buffer size
                                             size_t wideLength = wcslen(text);
                                             size_t mbBufferSize =
                                                 wideLength * 4 + 1; // 4 bytes per character worst case

                                             // Create buffer and convert
                                             std::vector<char> mbBuffer(mbBufferSize);
                                             wcstombs_s(nullptr, mbBuffer.data(), mbBufferSize, text, wideLength);

                                             // Create string from the buffer
                                             std::string result = mbBuffer.data();

                                             Cbuf_AddText(0, result.c_str());
                                         }
                                         else
                                         {
                                             DbgPrint("Keyboard operation failed or was canceled\n");
                                         }
                                     });

    if (!success)
    {
        DbgPrint("Failed to open keyboard UI\n");
    }
}

Detour CL_GamepadButtonEvent_Detour;

void CL_GamepadButtonEvent_Hook(int localClientNum, int controllerIndex, int key, int down, unsigned int time)
{
    CL_GamepadButtonEvent_Detour.GetOriginal<decltype(CL_GamepadButtonEvent)>()(localClientNum, controllerIndex, key,
                                                                                down, time);

    // Check if the client is disconnected (main menu)
    if (clientUIActives[localClientNum].connectionState == CA_DISCONNECTED)
    {
        if (key == K_BUTTON_RSTICK && down)
        {
            Cmd_cmdinput_f();
        }
    }
}

Detour Load_MapEntsPtr_Detour;

void Load_MapEntsPtr_Hook()
{
    // TODO: don't write null byte to file
    // and add null byte to entityString when reading from file

    DbgPrint("Load_MapEntsPtr_Hook\n");

    // TODO: write comment what this is ***
    // Get pointer to pointer stored at 0x82475914
    MapEnts **varMapEntsPtr = *(MapEnts ***)0x82475914;

    Load_MapEntsPtr_Detour.GetOriginal<decltype(&Load_MapEntsPtr_Hook)>()();

    // Validate pointer before dereferencing
    if (varMapEntsPtr && *varMapEntsPtr)
    {
        MapEnts *mapEnts = *varMapEntsPtr;

        // Write stock map ents to disk
        std::string file_path = DUMP_DIR;
        file_path += std::string("\\") + mapEnts->name;
        file_path += ".ents";                                        //  iw4x naming convention
        std::replace(file_path.begin(), file_path.end(), '/', '\\'); // Replace forward slashes with backslashes
        filesystem::write_file_to_disk(file_path.c_str(), mapEnts->entityString, mapEnts->numEntityChars);

        // Use new ConfigModule API
        // Load map ents from file
        // Path to check for existing entity file
        std::string raw_file_path = Config::GetModBasePath();

        raw_file_path += std::string("\\") + mapEnts->name;
        raw_file_path += ".ents";                                            // IW4x naming convention
        std::replace(raw_file_path.begin(), raw_file_path.end(), '/', '\\'); // Replace forward slashes with backslashes

        // If the file exists, replace entityString
        if (filesystem::file_exists(raw_file_path))
        {
            DbgPrint("Found entity file: %s\n", raw_file_path.c_str());
            std::string new_entity_string = filesystem::read_file_to_string(raw_file_path);
            if (!new_entity_string.empty())
            {
                // Allocate new memory and copy the data
                size_t new_size = new_entity_string.size() + 1; // Include null terminator
                char *new_memory = static_cast<char *>(malloc(new_size));

                if (new_memory)
                {
                    memcpy(new_memory, new_entity_string.c_str(), new_size); // Copy with null terminator

                    // Update the entityString pointer to point to the new memory
                    mapEnts->entityString = new_memory;

                    // // Update numEntityChars
                    // mapEnts->numEntityChars = static_cast<int>(new_entity_string.size());	// unnecessary

                    DbgPrint("Replaced entityString from file: %s\n", raw_file_path.c_str());
                }
                else
                {
                    DbgPrint("Failed to allocate memory for entityString replacement.\n");
                }
            }
        }
    }
    else
    {
        DbgPrint("Hooked Load_MapEntsPtr: varMapEntsPtr is NULL or invalid.\n");
    }
}

Detour UI_Refresh_Detour;

// ---- Menu wordmark null (360 offsets, guarded) ----
// Confirmed on 360: menuDef.itemCount@0xB0, menuDef.items@0x130; windowDef is +0xC vs PC
// (foreColor@0x64), so itemDef.window.background@0xA4; Material.name@0x00.
// dc=UiContext[0]=0x849F2DF0; dc->Menus[]@0x30; dc->menuCount@0x830.
// Every pointer is range+alignment checked before use, so a wrong offset can only skip an
// item -- it can never dereference garbage or corrupt memory. Sets the matching item's
// window.style to EMPTY (draws nothing). Idempotent and re-applies after a menu reload.
static inline bool Menu_PtrOk(const void *p)
{
    const unsigned int a = reinterpret_cast<unsigned int>(p);
    return a >= 0x00010000u && a < 0xD0000000u && (a & 3u) == 0u;
}

static void Menu_WordmarkProof()
{
    char *dc = reinterpret_cast<char *>(0x849F2DF0);
    const int menuCount = *reinterpret_cast<int *>(dc + 0x830);
    if (menuCount <= 0 || menuCount > 512)
        return;
    char **menus = reinterpret_cast<char **>(dc + 0x30);
    for (int i = 0; i < menuCount; i++)
    {
        char *m = menus[i];
        if (!Menu_PtrOk(m))
            continue;
        const int itemCount = *reinterpret_cast<int *>(m + 0xB0);
        char **items = *reinterpret_cast<char ***>(m + 0x130);
        if (itemCount <= 0 || itemCount > 1024 || !Menu_PtrOk(items))
            continue;
        for (int j = 0; j < itemCount; j++)
        {
            char *it = items[j];
            if (!Menu_PtrOk(it))
                continue;
            char **pbg = reinterpret_cast<char **>(it + 0xA4); // window.background (Material*)
            char *bg = *pbg;
            if (!Menu_PtrOk(bg))
                continue;
            const char *mat = *reinterpret_cast<const char **>(bg); // Material.name @ 0x00
            if (!Menu_PtrOk(mat))
                continue;
            if (strcmp(mat, "logo_cod2") == 0)
            {
                // WINDOW_STYLE_EMPTY (0) draws nothing; nulling the background under
                // WINDOW_STYLE_SHADER falls back to the missing-material checker. style is
                // unshifted at 0x38. Set once (skip if already hidden) so it never spams.
                int *pstyle = reinterpret_cast<int *>(it + 0x38);
                if (*pstyle != 0)
                {
                    *pstyle = 0;
                    DbgPrint("[codxe][menu] hid logo_cod2 in '%s' item %d\n",
                             *reinterpret_cast<const char **>(m), j);
                }
            }
        }
    }
}

// ---- HUD menudef hide-by-name (menu_hide) + one-shot name dump (menu_dump) ----
// menu_dump 1: DbgPrint every loaded menuDef name + item count, once per enable
// (search the Xenia log for [codxe][menudump]); set it back to 0 to re-arm.
// menu_hide "a b c": SPACE-separated menuDef names; every item in a matching
// menu gets window.style = EMPTY (0) -- the exact safe walk + pointer checks of
// Menu_WordmarkProof above. Idempotent; re-applies after menu reloads. Used to
// kill native HUD menudefs (e.g. the "Tied 0 - 0" scorebar) that no dvar gates.
// Both dvars register from Events::OnDvarInit (Dvar_RegisterString hangs at
// DLL_PROCESS_ATTACH on current Xenia -- see the cg.cpp v124/v125 notes).
static dvar_s *menu_dump = nullptr;
static dvar_s *menu_hide = nullptr;

static bool Menu_NameInList(const char *name, const char *list)
{
    const char *p = list;
    const int nlen = (int)strlen(name);
    while (*p)
    {
        while (*p == ' ')
            p++;
        const char *q = p;
        while (*q && *q != ' ')
            q++;
        const int len = (int)(q - p);
        if (len > 0 && len == nlen && strncmp(name, p, (size_t)len) == 0)
            return true;
        p = q;
    }
    return false;
}

// Both menu contexts share the layout Menus_FindByName (0x821DE230) reads:
// Menus[] @ ctx+0x30, menuCount @ ctx+0x830.
//   UI  (frontend/popups): UiContext[0] = 0x849F2DF0 (Menu_WordmarkProof above)
//   HUD (in-game hud.menu family): clientNum*0x1478 + 0x823ED5A8 -- Ghidra:
//   CG code (e.g. 0x8231E3A0) passes exactly this to Menus_FindByName.
static char *Menu_Ctx(int which)
{
    if (which == 0)
        return reinterpret_cast<char *>(0x849F2DF0);
    return reinterpret_cast<char *>(0x823ED5A8); // HUD context, client 0
}

static void Menu_DumpNames()
{
    static bool s_dumped = false;
    if (menu_dump == nullptr || !menu_dump->current.enabled)
    {
        s_dumped = false;
        return;
    }
    if (s_dumped)
        return;
    s_dumped = true;
    for (int c = 0; c < 2; c++)
    {
        char *dc = Menu_Ctx(c);
        const int menuCount = *reinterpret_cast<int *>(dc + 0x830);
        if (menuCount <= 0 || menuCount > 512)
        {
            DbgPrint("[codxe][menudump] ctx %d: bad count %d\n", c, menuCount);
            continue;
        }
        char **menus = reinterpret_cast<char **>(dc + 0x30);
        DbgPrint("[codxe][menudump] ctx %d BEGIN (%d menus)\n", c, menuCount);
        for (int i = 0; i < menuCount; i++)
        {
            char *m = menus[i];
            if (!Menu_PtrOk(m))
                continue;
            const char *name = *reinterpret_cast<const char **>(m);
            if (!Menu_PtrOk(name))
                continue;
            const int itemCount = *reinterpret_cast<int *>(m + 0xB0);
            DbgPrint("[codxe][menudump] ctx %d %d: '%s' items=%d\n", c, i, name, itemCount);
            // Layout probe: for menus listed in menu_hide, hex-dump each item's
            // first 0x100 bytes (8 words per line) so the log reveals where the
            // rect / foreColor / text pointer REALLY live on this build. The
            // "Tied 0 - 0" text is yellow -> its foreColor reads 1.0,1.0,0.0,1.0
            // (0x3F800000 0x3F800000 0x00000000 0x3F800000) somewhere in there.
            if (menu_hide != nullptr && menu_hide->current.string != nullptr &&
                Menu_NameInList(name, menu_hide->current.string))
            {
                char **items = *reinterpret_cast<char ***>(m + 0x130);
                if (itemCount > 0 && itemCount <= 1024 && Menu_PtrOk(items))
                {
                    for (int j = 0; j < itemCount; j++)
                    {
                        char *it = items[j];
                        if (!Menu_PtrOk(it))
                            continue;
                        unsigned int *w = reinterpret_cast<unsigned int *>(it);
                        // 4 hex words per line: PPC passes only 8 args in
                        // registers (r3-r10); fmt+name+idx+ofs leaves exactly 4
                        // slots. The old 8-word lines printed stack garbage in
                        // words 5-8 (identical trailing values on every line).
                        for (int k = 0; k < 0x40; k += 4)
                        {
                            DbgPrint("[codxe][itemdump] '%s' it%d +%03x: %08x %08x %08x %08x\n",
                                     name, j, k * 4, w[k], w[k + 1], w[k + 2], w[k + 3]);
                        }
                    }
                }
            }
        }
        DbgPrint("[codxe][menudump] ctx %d END\n", c);
    }
}

static void Menu_HideByName()
{
    if (menu_hide == nullptr)
        return;
    const char *list = menu_hide->current.string;
    if (list == nullptr || list[0] == '\0')
        return;
    for (int c = 0; c < 2; c++)
    {
    char *dc = Menu_Ctx(c);
    const int menuCount = *reinterpret_cast<int *>(dc + 0x830);
    if (menuCount <= 0 || menuCount > 512)
        continue;
    char **menus = reinterpret_cast<char **>(dc + 0x30);
    for (int i = 0; i < menuCount; i++)
    {
        char *m = menus[i];
        if (!Menu_PtrOk(m))
            continue;
        const char *name = *reinterpret_cast<const char **>(m);
        if (!Menu_PtrOk(name) || !Menu_NameInList(name, list))
            continue;
        const int itemCount = *reinterpret_cast<int *>(m + 0xB0);
        char **items = *reinterpret_cast<char ***>(m + 0x130);
        if (itemCount <= 0 || itemCount > 1024 || !Menu_PtrOk(items))
            continue;
        for (int j = 0; j < itemCount; j++)
        {
            char *it = items[j];
            if (!Menu_PtrOk(it))
                continue;
            // style = EMPTY kills the item's BACKGROUND only; TEXT items keep
            // drawing their string (seen on 'scorebar': panel gone, "Tied 0-0"
            // text stayed). itemdump proved foreColor RGBA sits at +0x64..+0x70
            // on this build: scorebar it1 = (0.3,1,0.3) green friendly score,
            // it2 = (1,0.3,0.3) red enemy score, it3 = (1,1,0.3) yellow "Tied"
            // text. The old +0x7C write hit an unrelated field. Zero all four
            // floats (RGB + alpha) every refresh so fade/exp code cannot
            // restore them.
            int *pstyle = reinterpret_cast<int *>(it + 0x38);
            if (*pstyle != 0)
            {
                *pstyle = 0;
                DbgPrint("[codxe][menu] menu_hide: blanked '%s' item %d\n", name, j);
            }
            float *pfore = reinterpret_cast<float *>(it + 0x64);
            pfore[0] = 0.0f;   // R
            pfore[1] = 0.0f;   // G
            pfore[2] = 0.0f;   // B
            pfore[3] = 0.0f;   // A (@ +0x70)
        }
    }
    }
}

// ---- Front-end safe-area enforcement ----
// safeArea_horizontal/vertical are CLIENT dvars the server pushes to 0.99 during a match
// (promodSettings in main.gsc, pushed via makeDvarServerInfo). The GSC reset
// (xn_safearea_reset_watcher in _bot.gsc) only fires on "game_ended", so a player who
// QUITS mid-match never gets reset -- they return to the front-end main menu with 0.99
// still latched, which shifts the menu. UI_Refresh runs client-side in the front-end, so
// force the menu safe area here whenever we are disconnected (no game running). This is
// timing-proof: it does not matter how the player left the match.
//
// One-shot per front-end entry (re-armed once a game is active) so it never spams the
// command buffer and never fights an in-match value.
//
// XN_MENU_SAFEAREA: 1.0 = full screen (correct on Xenia). For a real overscan TV, lower
// these toward ~0.95 to pull menu content off the cut-off edges. Change ONE place here.
#define XN_MENU_SAFEAREA_H "1"
#define XN_MENU_SAFEAREA_V "1"

static void Menu_EnforceFrontendSafeArea(int localClientNum)
{
    static bool s_applied = false;
    const bool inFrontend = (clientUIActives[localClientNum].connectionState == CA_DISCONNECTED);
    if (inFrontend)
    {
        if (!s_applied)
        {
            Cbuf_AddText(localClientNum,
                         "safeArea_horizontal " XN_MENU_SAFEAREA_H "; "
                         "safeArea_vertical " XN_MENU_SAFEAREA_V "\n");
            s_applied = true;
            DbgPrint("[codxe][menu] front-end safe area forced to (%s, %s)\n", XN_MENU_SAFEAREA_H,
                     XN_MENU_SAFEAREA_V);
        }
    }
    else
    {
        s_applied = false; // re-arm for the next return to the front-end
    }
}

void UI_Refresh_Hook(int localClientNum)
{
    UI_Refresh_Detour.GetOriginal<decltype(UI_Refresh)>()(localClientNum);
    CheckKeyboardCompletion();

    // Console keyboard pump for the FRONT-END. In-game the pump runs from the
    // console module's own CL_Input detour; CL_Input does not tick in the shell,
    // so it has to be driven from here too. Upstream uses Events::OnUIRefresh for
    // this, but UI_Refresh is already detoured right here -- a second detour on the
    // same function would overwrite this one's prologue, so we just call it.
    console::frame();

    // Keep the front-end main menu from inheriting the in-match 0.99 safe area.
    Menu_EnforceFrontendSafeArea(localClientNum);

    Menu_WordmarkProof();
    Menu_DumpNames();
    Menu_HideByName();

    // Diagnostic: dump the full resident image list once, after the shell is up,
    // to locate the real main-menu wordmark asset. Does not affect replacement
    // (that runs at load time in the link hook).
    static bool s_manifestOnce = false;
    if (!s_manifestOnce && !Config::GetModBasePath().empty() && Frontend_images_resident())
    {
        Write_image_manifest();
        s_manifestOnce = true;
    }
}

/**
 * Patch out the signature checks used during fastfile authentication.
 * Signature data must still be present in the fastfile structure, but the values themselves may be zeroed.
 */
void DisableFastfileAuth()
{
    // DBX_AuthLoad_ValidateHash
    *(volatile uint32_t *)0x822B2994 = 0x60000000;
    *(volatile uint32_t *)0x822B2A34 = 0x60000000;
    *(volatile uint32_t *)0x822B2D2C = 0x60000000;

    // DBX_AuthLoad_ValidateSignature
    *(volatile uint32_t *)0x822B2D44 = 0x60000000;
}

/**
 * Suppress the world muzzle-flash spawn -- its light element is the firing
 * "glow" that lights nearby geometry when you shoot (more visible in dark
 * spots). 82316338 is the world-flash-only spawn; its sole caller is the bl
 * at 0x823176B0 inside 82317688. NOP that call so no weapon entity (including
 * the local view model) spawns a world flash. Load-time .text write.
 */
void DisableWorldMuzzleFlash()
{
    *(volatile uint32_t *)0x823176B0 = 0x60000000; // nop (was: bl 0x82316338) render-path muzzle flash
    DbgPrint("[ProMod] world muzzle-flash spawn nopped (glow)\n");
}
void DisableViewMuzzleFlash()
{
    *(volatile uint32_t *)0x82314BC4 = 0x60000000; // nop: view (first-person) muzzle-flash spawn, CG_EntityEvent caseD_3 -> 8230A708
    DbgPrint("[ProMod] view muzzle-flash spawn nopped\n");
}
void DisableMuzzleFlashEventSpawn()
{
    *(volatile uint32_t *)0x82314B6C = 0x60000000; // nop: muzzle-flash spawn, CG_EntityEvent fire event
    DbgPrint("[ProMod] muzzle-flash event spawn nopped\n");
}

void DisableMuzzleFlashLocalSpawn()
{
    *(volatile uint32_t *)0x822F96F4 = 0x60000000; // nop: per-shot local muzzle-flash spawn (822F9620)
    DbgPrint("[ProMod] muzzle-flash local spawn nopped\n");
}
void DisableHeavyImpactOverlay()
{
    *(volatile uint32_t *)0x82312EC0 = 0x60000000; // nop: drop the DAT_823f2b0c overlay on heavy bullet impacts (CG_EntityEvent)
    DbgPrint("[ProMod] heavy impact overlay nopped\n");
}
void DisableFireEffectSpawns()
{
    // CG_EntityEvent EV_FIRE cases (caseD_41..44): looping fire-effect spawn
    // from per-client emitter cache slot (weapon+0xf13)+0x5478 -> Function_823004A0.
    // Sibling of the muzzle-flash emitter (0x113b) already killed.
    // Each case is spawn-only (no sound/recoil/anim) -> NOPing the bl is safe.
    *(volatile uint32_t*)0x82314F2Cu = 0x60000000u; // caseD_41
    *(volatile uint32_t*)0x82314F84u = 0x60000000u; // caseD_42
    *(volatile uint32_t*)0x82314FDCu = 0x60000000u; // caseD_43
    *(volatile uint32_t*)0x82315034u = 0x60000000u; // caseD_44
    DbgPrint("[ProMod] fire-effect spawns nopped (glow)\n");
}
// Suppress the first-person muzzle DYNAMIC LIGHT -- the firing "glow" that lights
// nearby geometry (worse in the dark). 82168BC8 adds a scene dlight; the call at
// 0x823179C4 inside the viewmodel render (82317880) adds it at the muzzle, gated by
// the 0x584 muzzle-effect light handle. It is NOT the 0x164 flash sprite and is in a
// light list r_dlightLimit does not govern -- which is why every prior null/NOP missed
// it. NOP only this call site so all other dynamic lights (explosions, flares) survive.
void DisableMuzzleFlashLight()
{
    *(volatile uint32_t *)0x823179C4 = 0x60000000; // nop (was: bl 0x82168BC8)
    DbgPrint("[ProMod] muzzle-flash dlight nopped (glow)\n");
}
// DECISIVE GLOW TEST: 823004A0 is the named-effect spawn primitive -- the sole caller
// of the emitter name-lookup (822ffcc0), so every registered named FX (muzzle flash,
// fire effects, shell ejects) spawns through it. Four of its callers (EV_FIRE caseD)
// are already NOP'd with no effect; the muzzle flash must reach it via the local-
// prediction callers (82320a80 / 823006xx) that Ghidra left unanalyzed. blr the
// primitive to kill ALL spawns through it. If the glow dies, this is the path -- next
// build restores shells by NOPing only the muzzle caller. Temporarily removes shells.
void DisableNamedFireEffectSpawn()
{
    *(volatile uint32_t *)0x823004A0 = 0x4E800020; // blr  (named-effect spawn primitive)
    DbgPrint("[ProMod] named fire-effect spawn primitive blr'd (glow test)\n");
}

// ===== v183: team chat [prefix] from g_TeamName dvars =====
// The 360 G_Say (0x8227C9E8) HARDCODES the say_team prefix: sessionTeam 1
// (axis) -> 0x82062da4 "GAME_OPFOR", else -> 0x82062db0 "GAME_MARINES"
// (lis r11 / addi r25 pairs at 0x8227CAD0..0x8227CAE0). PC 1.7+ reads
// g_TeamName_Axis/Allies there instead (cod4x g_sv_cmds.c G_Say), which is
// why promod team names never showed in 360 chat. Fix: retarget the two
// pointer loads (load-time .text write, same technique as the effect-blr
// patches -- Xenia translates after we patch) at DLL buffers that a frame
// hook keeps in sync with the dvars. Empty dvar -> stock localized refs, so
// behavior is byte-identical to stock until GSC applies team names
// (bw_apply_team_names in _menu.gsc writes g_TeamName_* every map).
static char xn_chat_axis[64]   = "GAME_OPFOR";
static char xn_chat_allies[64] = "GAME_MARINES";

static void Xn_CopyTeamName(char *dst, const char *src, const char *fallback)
{
    if (src == nullptr || src[0] == '\0')
        src = fallback;
    int i = 0;
    for (; i < 63 && src[i] != '\0'; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

static void Xn_SyncChatTeamNames()
{
    Xn_CopyTeamName(xn_chat_axis,   Dvar_GetString("g_TeamName_Axis"),   "GAME_OPFOR");
    Xn_CopyTeamName(xn_chat_allies, Dvar_GetString("g_TeamName_Allies"), "GAME_MARINES");
}

static void Xn_InstallChatTeamNamePatch()
{
    // lis r11, ha16(buf)  = 0x3D600000 | ha ; addi r25, r11, lo16 = 0x3B2B0000 | lo
    unsigned int a  = (unsigned int)(uintptr_t)xn_chat_axis;
    unsigned int lo = a & 0xFFFF;
    unsigned int ha = ((a >> 16) + ((lo & 0x8000) ? 1 : 0)) & 0xFFFF;
    *(volatile uint32_t *)0x8227CAD0 = 0x3D600000 | ha;
    *(volatile uint32_t *)0x8227CAD4 = 0x3B2B0000 | lo;

    a  = (unsigned int)(uintptr_t)xn_chat_allies;
    lo = a & 0xFFFF;
    ha = ((a >> 16) + ((lo & 0x8000) ? 1 : 0)) & 0xFFFF;
    *(volatile uint32_t *)0x8227CADC = 0x3D600000 | ha;
    *(volatile uint32_t *)0x8227CAE0 = 0x3B2B0000 | lo;

    DbgPrint("[codxe][chat] G_Say teamname pointers -> DLL buffers (%08x/%08x)\n",
             (unsigned int)(uintptr_t)xn_chat_axis, (unsigned int)(uintptr_t)xn_chat_allies);
}

IW3_MP_Plugin::IW3_MP_Plugin()
{
    DisableFastfileAuth();
    // Glow-hunt spawn/effect suppressors removed. The firing glow is now fixed in
    // cg.cpp by nulling the real viewFlash handle (weaponDef+0x14C); with the handle
    // null the flash cannot spawn, so these .text-write nops are obsolete. They were
    // collateral-killing shell ejects (DisableFireEffectSpawns) and car-explosion
    // effects + their sounds (DisableNamedFireEffectSpawn blr's the named-effect
    // spawn primitive 823004A0). Removed to restore normal effect spawning. If a
    // future cleanup wants the heavy-impact-overlay tweak back, re-add ONLY
    // DisableHeavyImpactOverlay() -- it is unrelated to shells/car FX.

    // Special modules need to be registered first
    RegisterModule(new Config());
    RegisterModule(new Events());

    RegisterModule(new cg());
    RegisterModule(new cj_tas());
    RegisterModule(new clipmap());
    RegisterModule(new console());
    RegisterModule(new cmds());
    RegisterModule(new g_scr_main());
    RegisterModule(new gsc_client_fields());
    RegisterModule(new gsc_functions());
    RegisterModule(new gsc_hud_elem());
    RegisterModule(new gsc_methods());
    RegisterModule(new image_loader());
    RegisterModule(new pm());
    RegisterModule(new mpsp());
    RegisterModule(new scr_parser());
    RegisterModule(new sv_bots());

    UI_Refresh_Detour = Detour(UI_Refresh, UI_Refresh_Hook);
    UI_Refresh_Detour.Install();

    CL_GamepadButtonEvent_Detour = Detour(CL_GamepadButtonEvent, CL_GamepadButtonEvent_Hook);
    CL_GamepadButtonEvent_Detour.Install();

    Load_MapEntsPtr_Detour = Detour(Load_MapEntsPtr, Load_MapEntsPtr_Hook);
    Load_MapEntsPtr_Detour.Install();

    cmd_function_s *cmdinput_VAR = new cmd_function_s;
    Cmd_AddCommandInternal("cmdinput", Cmd_cmdinput_f, cmdinput_VAR);

    Xn_InstallChatTeamNamePatch();   // v183: chat [prefix] follows g_TeamName dvars

    Events::OnCG_DrawActive([]() {
        CheckKeyboardCompletion();
        Xn_SyncChatTeamNames();   // v183: cheap two-dvar copy per frame
    });

    // menu_dump / menu_hide (see the hide-by-name block above). String dvars
    // MUST register from OnDvarInit, not at DLL attach (cg.cpp v124/v125).
    Events::OnDvarInit([]() {
        menu_dump = Dvar_RegisterBool("menu_dump", false, 0,
            "One-shot DbgPrint of every loaded menuDef name ([codxe][menudump])");
        menu_hide = Dvar_RegisterString("menu_hide", "", DVAR_FLAG_NONE,
            "Space-separated menuDef names whose items are hidden (style=EMPTY)");
    });
}

IW3_MP_Plugin::~IW3_MP_Plugin()
{
    UI_Refresh_Detour.Remove();
    CL_GamepadButtonEvent_Detour.Remove();
    Load_MapEntsPtr_Detour.Remove();
}

} // namespace mp
} // namespace iw3

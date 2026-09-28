#pragma once

#include "pch.h"

namespace iw3
{
namespace mp
{

struct GfxImage;

// Link-time replace/null for a single image. Called from
// DB_LinkXAssetEntry_Hook (mpsp.cpp) for every ASSET_TYPE_IMAGE that links,
// so themed images are swapped before anything can draw them.
void Image_Replace_OnLink(GfxImage *image);

// Early boot pass. Driven from Com_sprintf_Hook (mpsp.cpp) until disarmed:
// polls DB_FindXAssetEntry for every images/*.null and images/*.dds work item
// and nulls/replaces each image the moment it becomes resident. Covers shell
// images (logo_cod2 in ui.ff) that are resident before codxe attaches and so
// never pass through the link hook -- without this they stay vanilla until
// the first CG_RegisterGraphics, i.e. visibly wrong for seconds at loadup.
void Image_EarlyBootPass();

// True once the shell background image is loaded. Used by the UI_Refresh hook
// (main.cpp) to fire the front-end replace on the earliest frame the menu
// images exist.
bool Frontend_images_resident();

// Diagnostic: dump every resident image's spec (name/dims/format/mips) to a
// text file. Called from the shell hook in main.cpp.
void Write_image_manifest();

class image_loader : public Module
{

  public:
    image_loader();
    ~image_loader();

    const char *get_name() override
    {
        return "image_loader";
    };
};

} // namespace mp
} // namespace iw3

#include "pch.h"
#include "common/config.h"
#include "image_loader.h"
#include "g_scr_main.h"
#include <unordered_set>   // v217: loose-override name cache

// Forgive me for this dreadful code. It was hacked together until semi working and not touched since.
// TODO: refactor and generalise for the other games.

namespace
{

// TODO: MAKEFOURCC('D', 'X', 'T', '1');
// DDS Constants
const uint32_t DDS_MAGIC = MAKEFOURCC('D', 'D', 'S', ' ');
const uint32_t DDS_HEADER_SIZE = 124;
const uint32_t DDS_PIXEL_FORMAT_SIZE = 32;
const uint32_t DDSD_CAPS = 0x1;
const uint32_t DDSD_HEIGHT = 0x2;
const uint32_t DDSD_WIDTH = 0x4;
const uint32_t DDSD_PIXELFORMAT = 0x1000;
const uint32_t DDSD_LINEARSIZE = 0x80000;
const uint32_t DDPF_FOURCC = 0x4;
const uint32_t DDPF_RGB = 0x40;
const uint32_t DDPF_ALPHAPIXELS = 0x1;
const uint32_t DDSCAPS_TEXTURE = 0x1000;
const uint32_t DDSCAPS_MIPMAP = 0x400000;
const uint32_t DDPF_LUMINANCE = 0x20000;

// DDS Pixel Formats (FourCC Codes)
const uint32_t DXT1_FOURCC = MAKEFOURCC('D', 'X', 'T', '1');
const uint32_t DXT3_FOURCC = MAKEFOURCC('D', 'X', 'T', '3');
const uint32_t DXT5_FOURCC = MAKEFOURCC('D', 'X', 'T', '5');
const uint32_t DXN_FOURCC = MAKEFOURCC('A', 'T', 'I', '2'); // (DXN / BC5)

// Additional DDS Cubemap Flags
const uint32_t DDSCAPS2_CUBEMAP = 0x200;
const uint32_t DDSCAPS2_CUBEMAP_POSITIVEX = 0x400;
const uint32_t DDSCAPS2_CUBEMAP_NEGATIVEX = 0x800;
const uint32_t DDSCAPS2_CUBEMAP_POSITIVEY = 0x1000;
const uint32_t DDSCAPS2_CUBEMAP_NEGATIVEY = 0x2000;
const uint32_t DDSCAPS2_CUBEMAP_POSITIVEZ = 0x4000;
const uint32_t DDSCAPS2_CUBEMAP_NEGATIVEZ = 0x8000;

// DDS Header Structure (with inline endian swapping)
struct DDSHeader
{
    uint32_t magic;
    uint32_t size;
    uint32_t flags;
    uint32_t height;
    uint32_t width;
    uint32_t pitchOrLinearSize;
    uint32_t depth;
    uint32_t mipMapCount;
    uint32_t reserved1[11];
    struct
    {
        uint32_t size;
        uint32_t flags;
        uint32_t fourCC;
        uint32_t rgbBitCount;
        uint32_t rBitMask;
        uint32_t gBitMask;
        uint32_t bBitMask;
        uint32_t aBitMask;
    } pixelFormat;
    uint32_t caps;
    uint32_t caps2;
    uint32_t caps3;
    uint32_t caps4;
    uint32_t reserved2;
};

static_assert(sizeof(DDSHeader) == 128, "");

struct DDSImage
{
    DDSHeader header;
    std::vector<uint8_t> data;
};

// Function to swap all necessary fields from little-endian to big-endian
void SwapDDSHeaderEndian(DDSHeader &header)
{
    header.magic = _byteswap_ulong(header.magic);
    header.size = _byteswap_ulong(header.size);
    header.flags = _byteswap_ulong(header.flags);
    header.height = _byteswap_ulong(header.height);
    header.width = _byteswap_ulong(header.width);
    header.pitchOrLinearSize = _byteswap_ulong(header.pitchOrLinearSize);
    header.depth = _byteswap_ulong(header.depth);
    header.mipMapCount = _byteswap_ulong(header.mipMapCount);

    for (int i = 0; i < 11; i++)
        header.reserved1[i] = _byteswap_ulong(header.reserved1[i]);

    header.pixelFormat.size = _byteswap_ulong(header.pixelFormat.size);
    header.pixelFormat.flags = _byteswap_ulong(header.pixelFormat.flags);
    header.pixelFormat.fourCC = _byteswap_ulong(header.pixelFormat.fourCC);
    header.pixelFormat.rgbBitCount = _byteswap_ulong(header.pixelFormat.rgbBitCount);
    header.pixelFormat.rBitMask = _byteswap_ulong(header.pixelFormat.rBitMask);
    header.pixelFormat.gBitMask = _byteswap_ulong(header.pixelFormat.gBitMask);
    header.pixelFormat.bBitMask = _byteswap_ulong(header.pixelFormat.bBitMask);
    header.pixelFormat.aBitMask = _byteswap_ulong(header.pixelFormat.aBitMask);

    header.caps = _byteswap_ulong(header.caps);
    header.caps2 = _byteswap_ulong(header.caps2);
    header.caps3 = _byteswap_ulong(header.caps3);
    header.caps4 = _byteswap_ulong(header.caps4);
    header.reserved2 = _byteswap_ulong(header.reserved2);
}

DDSImage ReadDDSFile(const std::string &filepath)
{
    DDSImage ddsImage;
    std::ifstream file(filepath, std::ios::binary);

    if (!file.is_open())
    {
        DbgPrint("ERROR: Unable to open file: %s\n", filepath.c_str());
        return ddsImage; // Return empty DDSImage
    }

    // Read DDS header (raw, little-endian)
    file.read(reinterpret_cast<char *>(&ddsImage.header), sizeof(DDSHeader));

    // Swap only the magic number to big-endian for proper validation
    uint32_t magicSwapped = _byteswap_ulong(ddsImage.header.magic);

    if (magicSwapped != 0x20534444) // 'DDS ' in big-endian
    {
        DbgPrint("ERROR: Invalid DDS file: %s\n", filepath.c_str());
        file.close();
        return ddsImage;
    }

    // Swap header fields to big-endian for Xbox 360
    SwapDDSHeaderEndian(ddsImage.header);

    // Move to end of file to get total file size
    file.seekg(0, std::ios::end);
    std::streampos fileSize = file.tellg();

    // Ensure fileSize is valid before proceeding
    if (fileSize == std::streampos(-1))
    {
        DbgPrint("ERROR: Failed to determine file size.\n");
        file.close();
        return ddsImage;
    }

    // Move back to after the header
    file.seekg(sizeof(DDSHeader), std::ios::beg);

    // Compute data size safely
    size_t dataSize = static_cast<size_t>(fileSize) - sizeof(DDSHeader);

    // Read image data
    ddsImage.data.resize(dataSize);
    file.read(reinterpret_cast<char *>(ddsImage.data.data()), dataSize);

    file.close();

    // Debug output
    DbgPrint("INFO: DDS file '%s' loaded successfully.\n", filepath.c_str());
    DbgPrint("      Resolution: %ux%u\n", ddsImage.header.width, ddsImage.header.height);
    DbgPrint("      MipMaps: %u\n", ddsImage.header.mipMapCount);
    DbgPrint("      Data Size: %u bytes\n", static_cast<unsigned int>(dataSize));

    return ddsImage;
}

std::string extract_filename(const char *filename)
{
    std::string path(filename);

    // Find last backslash '\' or forward slash '/'
    size_t lastSlash = path.find_last_of("\\/");
    size_t start = (lastSlash == std::string::npos) ? 0 : lastSlash + 1;

    // Find last dot '.' (extension separator)
    size_t lastDot = path.find_last_of('.');
    size_t end = (lastDot == std::string::npos || lastDot < start) ? path.length() : lastDot;

    return path.substr(start, end - start);
}

void GPUEndianSwapTexture(std::vector<uint8_t> &pixelData, GPUENDIAN endianType)
{
    switch (endianType)
    {
    case GPUENDIAN_8IN16:
        XGEndianSwapMemory(pixelData.data(), pixelData.data(), XGENDIAN_8IN16, 2, pixelData.size() / 2);
        break;
    case GPUENDIAN_8IN32:
        XGEndianSwapMemory(pixelData.data(), pixelData.data(), XGENDIAN_8IN32, 4, pixelData.size() / 4);
        break;
    case GPUENDIAN_16IN32:
        XGEndianSwapMemory(pixelData.data(), pixelData.data(), XGENDIAN_16IN32, 4, pixelData.size() / 4);
        break;
    }
}

UINT CalculateMipLevelSize(UINT width, UINT height, UINT mipLevel, GPUTEXTUREFORMAT format)
{
    // Calculate dimensions for the requested mip level
    UINT mipWidth = max(1, width >> mipLevel);
    UINT mipHeight = max(1, height >> mipLevel);

    // Uncompressed A8R8G8B8: no 4x4 blocks, just w*h*4 bytes. Needed so the
    // Image_Replace_2D mip loop can walk an ARGB replacement (e.g. logo_cod2).
    if (format == GPUTEXTUREFORMAT_8_8_8_8)
        return mipWidth * mipHeight * 4;

    // Calculate size based on format
    UINT blockSize;
    switch (format)
    {
    case GPUTEXTUREFORMAT_DXT1:
        blockSize = 8; // 8 bytes per 4x4 block
        break;
    case GPUTEXTUREFORMAT_DXT2_3:
        blockSize = 16; // 16 bytes per 4x4 block
        break;
    case GPUTEXTUREFORMAT_DXT4_5:
        blockSize = 16; // 16 bytes per 4x4 block
        break;
    case GPUTEXTUREFORMAT_DXN:
        blockSize = 16; // 16 bytes per 4x4 block (two 8-byte channels)
        break;
    default:
        DbgPrint("CalculateMipLevelSize: Unsupported format %d\n", format);
        return 0;
    }

    // For block-compressed formats, calculate number of blocks
    // Each block is 4x4 pixels, so we need to round up to nearest block
    UINT blocksWide = (mipWidth + 3) / 4;
    UINT blocksHigh = (mipHeight + 3) / 4;

    // Calculate total size in bytes
    UINT sizeInBytes = blocksWide * blocksHigh * blockSize;

    return sizeInBytes;
}

} // namespace

namespace iw3
{
namespace mp
{

void Image_DbgPrint(const GfxImage *image)
{
    const int format = image->texture.basemap->Format.DataFormat;
    char *format_str;
    switch (format)
    {
    case GPUTEXTUREFORMAT_DXT1:
        format_str = "DXT1";
        break;
    case GPUTEXTUREFORMAT_DXT2_3:
        format_str = "DXT2_3";
        break;
    case GPUTEXTUREFORMAT_DXT4_5:
        format_str = "DXT4_5";
        break;
    case GPUTEXTUREFORMAT_DXN:
        format_str = "DXN";
        break;
    case GPUTEXTUREFORMAT_8:
        format_str = "8";
        break;
    case GPUTEXTUREFORMAT_8_8:
        format_str = "8_8";
        break;
    case GPUTEXTUREFORMAT_8_8_8_8:
        format_str = "8_8_8_8";
        break;
    default:
        format_str = "UNKNOWN";
        break;
    }

    XGTEXTURE_DESC SourceDesc;
    XGGetTextureDesc(image->texture.basemap, 0, &SourceDesc);
    BOOL IsBorderTexture = XGIsBorderTexture(image->texture.basemap);
    UINT MipTailBaseLevel = XGGetMipTailBaseLevel(SourceDesc.Width, SourceDesc.Height, IsBorderTexture);

    // SourceDesc.BitsPerPixel;
    // SourceDesc.BytesPerBlock;

    UINT MipLevelCount = image->texture.basemap->GetLevelCount();

    UINT BaseSize;
    XGGetTextureLayout(image->texture.basemap, 0, &BaseSize, 0, 0, 0, 0, 0, 0, 0, 0);

    Com_Printf(CON_CHANNEL_CONSOLEONLY,
               "Image_DbgPrint: Dumping image Name='%s', Type=%d, Dimensions=%dx%d, MipLevels=%d, MipTailBaseLevel=%d, "
               "Format=%s, BitsPerPixel=%d, BytesPerBlock=%d, Endian=%d, BaseSize=%d\n",
               image->name, image->mapType, image->width, image->height, MipLevelCount, MipTailBaseLevel, format_str,
               SourceDesc.BitsPerPixel, SourceDesc.BytesPerBlock, image->texture.basemap->Format.Endian, BaseSize);
}

void Image_Dump(const GfxImage *image)
{
    // TODO: cleanup empty files if failed

    Com_Printf(CON_CHANNEL_CONSOLEONLY, "Image_Dump: Dumping image '%s'\n", image->name);

    if (!image)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Null GfxImage!\n");
        return;
    }

    if (!image->pixels || image->baseSize == 0)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Image '%s' has no valid pixel data!\n", image->name);
        return;
    }

    if (image->mapType != MAPTYPE_2D && image->mapType != MAPTYPE_CUBE)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported map type %d!\n", image->mapType);
        return;
    }

    UINT BaseSize;
    XGGetTextureLayout(image->texture.basemap, 0, &BaseSize, 0, 0, 0, 0, 0, 0, 0, 0);

    DDSHeader header;
    memset(&header, 0, sizeof(DDSHeader));

    header.magic = _byteswap_ulong(DDS_MAGIC);
    header.size = _byteswap_ulong(DDS_HEADER_SIZE);
    header.flags = _byteswap_ulong(DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_LINEARSIZE);
    header.height = _byteswap_ulong(image->height);
    header.width = _byteswap_ulong(image->width);
    header.depth = _byteswap_ulong(image->depth);
    header.mipMapCount = _byteswap_ulong(image->texture.basemap->GetLevelCount());

    auto format = image->texture.basemap->Format.DataFormat;
    switch (format)
    {
    case GPUTEXTUREFORMAT_DXT1:
        header.pixelFormat.fourCC = _byteswap_ulong(DXT1_FOURCC);
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_DXT2_3:
        header.pixelFormat.fourCC = _byteswap_ulong(DXT3_FOURCC);
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_DXT4_5:
        header.pixelFormat.fourCC = _byteswap_ulong(DXT5_FOURCC);
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_DXN:
        header.pixelFormat.fourCC = _byteswap_ulong(DXN_FOURCC);
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_8:
        header.pixelFormat.flags = _byteswap_ulong(DDPF_LUMINANCE);
        header.pixelFormat.rgbBitCount = _byteswap_ulong(8);
        header.pixelFormat.rBitMask = _byteswap_ulong(0x000000FF);
        header.pixelFormat.gBitMask = 0;
        header.pixelFormat.bBitMask = 0;
        header.pixelFormat.aBitMask = 0;
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_8_8:
        header.pixelFormat.flags = _byteswap_ulong(DDPF_LUMINANCE | DDPF_ALPHAPIXELS);
        header.pixelFormat.rgbBitCount = _byteswap_ulong(16);
        header.pixelFormat.rBitMask = _byteswap_ulong(0x000000FF);
        header.pixelFormat.gBitMask = _byteswap_ulong(0x0000FF00);
        header.pixelFormat.bBitMask = 0;
        header.pixelFormat.aBitMask = 0;
        header.pitchOrLinearSize = BaseSize;
        break;
    case GPUTEXTUREFORMAT_8_8_8_8:
        header.pixelFormat.flags = _byteswap_ulong(DDPF_RGB | DDPF_ALPHAPIXELS);
        header.pixelFormat.rgbBitCount = _byteswap_ulong(32);
        header.pixelFormat.rBitMask = _byteswap_ulong(0x00FF0000);
        header.pixelFormat.gBitMask = _byteswap_ulong(0x0000FF00);
        header.pixelFormat.bBitMask = _byteswap_ulong(0x000000FF);
        header.pixelFormat.aBitMask = _byteswap_ulong(0xFF000000);
        header.pitchOrLinearSize = BaseSize;
        break;
    default:
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported texture format %d!\n", format);
        return;
    }

    // Set texture capabilities
    header.caps = _byteswap_ulong(DDSCAPS_TEXTURE | DDSCAPS_MIPMAP);

    // Handle Cubemaps
    if (image->mapType == mp::MAPTYPE_CUBE)
    {
        header.caps2 = _byteswap_ulong(DDSCAPS2_CUBEMAP | DDSCAPS2_CUBEMAP_POSITIVEX | DDSCAPS2_CUBEMAP_NEGATIVEX |
                                       DDSCAPS2_CUBEMAP_POSITIVEY | DDSCAPS2_CUBEMAP_NEGATIVEY |
                                       DDSCAPS2_CUBEMAP_POSITIVEZ | DDSCAPS2_CUBEMAP_NEGATIVEZ);
    }

    std::string filename = std::string(DUMP_DIR) + "\\" + "images";
    std::string sanitized_name = image->name;

    // Remove invalid characters
    sanitized_name.erase(std::remove_if(sanitized_name.begin(), sanitized_name.end(), [](char c) { return c == '*'; }),
                         sanitized_name.end());

    filename += "\\" + sanitized_name + ".dds";

    std::ofstream file(filename, std::ios::binary);
    if (!file)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Failed to open file: %s\n", filename.c_str());
        return;
    }

    if (image->mapType == MAPTYPE_CUBE)
    {
        file.write(reinterpret_cast<const char *>(&header), sizeof(DDSHeader));

        unsigned int face_size = 0;
        unsigned int rowPitch = 0;
        const GPUTEXTUREFORMAT format = static_cast<GPUTEXTUREFORMAT>(image->texture.basemap->Format.DataFormat);

        switch (format)
        {
        case GPUTEXTUREFORMAT_DXT1:
            face_size = (image->width / 4) * (image->height / 4) * 8;
            rowPitch = (image->width / 4) * 8; // 8 bytes per 4x4 block
            break;
        case GPUTEXTUREFORMAT_8_8_8_8:
            face_size = image->width * image->height * 4;
            rowPitch = image->width * 4; // 4 bytes per pixel
            break;
        default:
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported cube map format %d!\n", format);
            return;
        }

        // TODO: handle mip levels per face for cubemaps
        for (int i = 0; i < 6; i++)
        {
            unsigned char *face_pixels = image->pixels + (i * face_size); // Offset for each face

            std::vector<uint8_t> swappedFace(face_pixels, face_pixels + face_size);
            GPUEndianSwapTexture(swappedFace, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

            // Create buffer for linear texture data
            std::vector<uint8_t> linearFace(face_size);

            // Convert tiled texture to linear layout using XGUntileTextureLevel
            XGUntileTextureLevel(image->width,               // Width
                                 image->height,              // Height
                                 0,                          // Level (base level)
                                 static_cast<DWORD>(format), // GpuFormat
                                 0,                          // Flags (no special flags)
                                 linearFace.data(),          // pDestination (linear output)
                                 rowPitch,                   // RowPitch
                                 nullptr,                    // pPoint (no offset)
                                 swappedFace.data(),         // pSource (tiled input)
                                 nullptr                     // pRect (entire texture)
            );

            file.write(reinterpret_cast<const char *>(linearFace.data()), linearFace.size());
        }

        file.close();
    }
    else if (image->mapType == MAPTYPE_2D)
    {
        // TODO: write mip levels
        file.write(reinterpret_cast<const char *>(&header), sizeof(DDSHeader));

        std::vector<uint8_t> pixelData(image->pixels, image->pixels + image->baseSize);

        GPUEndianSwapTexture(pixelData, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

        // Create a linear data buffer to hold the untiled texture
        std::vector<uint8_t> linearData(image->baseSize);

        // Calculate row pitch based on format
        UINT rowPitch;
        auto format = image->texture.basemap->Format.DataFormat;

        switch (format)
        {
        case GPUTEXTUREFORMAT_DXT1:
        case GPUTEXTUREFORMAT_DXT2_3:
        case GPUTEXTUREFORMAT_DXT4_5:
        case GPUTEXTUREFORMAT_DXN:
            // Block compressed formats use 4x4 blocks
            rowPitch = ((image->width + 3) / 4) * (format == GPUTEXTUREFORMAT_DXT1 ? 8 : 16);
            break;
        case GPUTEXTUREFORMAT_8:
            rowPitch = image->width;
            break;
        case GPUTEXTUREFORMAT_8_8:
            rowPitch = image->width * 2;
            break;
        case GPUTEXTUREFORMAT_8_8_8_8:
            rowPitch = image->width * 4;
            break;
        default:
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported texture format %d!\n", format);
            return;
        }

        DbgPrint("Image_Dump: rowPitch=%d\n", rowPitch);

        // Call XGUntileTextureLevel to convert the tiled texture to linear format
        XGUntileTextureLevel(image->width,               // Width
                             image->height,              // Height
                             0,                          // Level (base level 0)
                             static_cast<DWORD>(format), // GpuFormat
                             XGTILE_NONPACKED,           // Flags (no special flags)
                             linearData.data(),          // pDestination
                             rowPitch,                   // RowPitch (calculated based on format)
                             nullptr,                    // pPoint (no offset)
                             pixelData.data(),           // pSource
                             nullptr                     // pRect (entire texture)
        );

        file.write(reinterpret_cast<const char *>(linearData.data()), linearData.size());

        file.close();
    }
    else
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported map type %d!\n", image->mapType);
        return;
    }
}

void Cmd_imagedump()
{
    ImageList imageList;
    R_GetImageList(&imageList);

    // images bundled in xex
    // auto g_imageProgs = reinterpret_cast<GfxImage *>(0x84FEA6D0);
    // for (unsigned int i = 0; i < 10; i++)
    // {
    //     imageList.image[imageList.count++] = &g_imageProgs[i];
    // }

    CreateDirectoryA(DUMP_DIR, 0);
    CreateDirectoryA((std::string(DUMP_DIR) + "\\images").c_str(), 0);
    CreateDirectoryA((std::string(DUMP_DIR) + "\\highmip").c_str(), 0);

    for (unsigned int i = 0; i < imageList.count; i++)
    {
        auto image = imageList.image[i];
        Image_DbgPrint(image);

        Image_Dump(image);
    }

    auto highmips = filesystem::list_files_in_directory("D:\\highmip");
    for (size_t i = 0; i < highmips.size(); ++i)
    {
        const std::string &filepath = "D:\\highmip\\" + highmips[i];
        Com_Printf(CON_CHANNEL_CONSOLEONLY, "Dumping highmip file: %s\n", filepath.c_str());
        std::string assetName = extract_filename(filepath.c_str());
        auto asset = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, assetName.c_str());
        if (!asset)
        {
            Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' not found in asset list!\n", assetName.c_str());
            continue;
        }

        auto image = asset->entry.asset.header.image;

        std::ifstream input_file(filepath,
                                 std::ios::binary | std::ios::ate); // Open file in binary mode and seek to end
        if (!input_file)
        {
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Failed to open file: %s\n", filepath.c_str());
            continue;
        }

        std::streamsize size = input_file.tellg();
        if (size < 0)
        {
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Failed to determine file size: %s\n", filepath.c_str());
            continue;
        }

        input_file.seekg(0, std::ios::beg);
        std::vector<uint8_t> buffer(static_cast<size_t>(size));

        if (input_file.read(reinterpret_cast<char *>(buffer.data()), size))
        {
            Com_Printf(CON_CHANNEL_CONSOLEONLY, "Read %d bytes from file.\n", size);
        }
        else
        {
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Error reading file: %s\n", filepath.c_str());
            continue;
        }

        auto width = image->width * 2;
        auto height = image->height * 2;
        auto baseSize = width * height * 4;

        DDSHeader header;
        memset(&header, 0, sizeof(DDSHeader));

        header.magic = _byteswap_ulong(DDS_MAGIC);
        header.size = _byteswap_ulong(DDS_HEADER_SIZE);
        header.flags = _byteswap_ulong(DDSD_CAPS | DDSD_HEIGHT | DDSD_WIDTH | DDSD_PIXELFORMAT | DDSD_LINEARSIZE);
        header.width = _byteswap_ulong(width);
        header.height = _byteswap_ulong(height);
        header.depth = _byteswap_ulong(image->depth);
        header.mipMapCount = _byteswap_ulong(1);
        header.caps = _byteswap_ulong(DDSCAPS_TEXTURE);
        header.pitchOrLinearSize = baseSize;

        auto format = image->texture.basemap->Format.DataFormat;
        switch (format)
        {
        case GPUTEXTUREFORMAT_DXT1:
            header.pixelFormat.fourCC = _byteswap_ulong(DXT1_FOURCC);

            break;
        case GPUTEXTUREFORMAT_DXT2_3:
            header.pixelFormat.fourCC = _byteswap_ulong(DXT3_FOURCC);

            break;
        case GPUTEXTUREFORMAT_DXT4_5:
            header.pixelFormat.fourCC = _byteswap_ulong(DXT5_FOURCC);

            break;
        case GPUTEXTUREFORMAT_DXN:
            header.pixelFormat.fourCC = _byteswap_ulong(DXN_FOURCC);

            break;
        case GPUTEXTUREFORMAT_8:
            header.pixelFormat.flags = _byteswap_ulong(DDPF_LUMINANCE);
            header.pixelFormat.rgbBitCount = _byteswap_ulong(8);
            header.pixelFormat.rBitMask = _byteswap_ulong(0x000000FF);
            header.pixelFormat.gBitMask = 0;
            header.pixelFormat.bBitMask = 0;
            header.pixelFormat.aBitMask = 0;

            break;
        case GPUTEXTUREFORMAT_8_8:
            header.pixelFormat.flags = _byteswap_ulong(DDPF_LUMINANCE | DDPF_ALPHAPIXELS);
            header.pixelFormat.rgbBitCount = _byteswap_ulong(16);
            header.pixelFormat.rBitMask = _byteswap_ulong(0x000000FF);
            header.pixelFormat.gBitMask = _byteswap_ulong(0x0000FF00);
            header.pixelFormat.bBitMask = 0;
            header.pixelFormat.aBitMask = 0;

            break;
        case GPUTEXTUREFORMAT_8_8_8_8:
            header.pixelFormat.flags = _byteswap_ulong(DDPF_RGB | DDPF_ALPHAPIXELS);
            header.pixelFormat.rgbBitCount = _byteswap_ulong(32);
            header.pixelFormat.rBitMask = _byteswap_ulong(0x00FF0000);
            header.pixelFormat.gBitMask = _byteswap_ulong(0x0000FF00);
            header.pixelFormat.bBitMask = _byteswap_ulong(0x000000FF);
            header.pixelFormat.aBitMask = _byteswap_ulong(0xFF000000);

            break;
        default:
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Unsupported texture format %d!\n", format);
            return;
        }

        // TODO: add sanity checks for format, size, etc.
        // TODO: handle filenames with unsupported characters for Windows

        auto output_filepath = std::string(DUMP_DIR) + "\\highmip\\" + assetName + ".dds";

        std::ofstream output_file(output_filepath, std::ios::binary);
        if (!output_file)
        {
            Com_PrintError(CON_CHANNEL_ERROR, "Image_Dump: Failed to open file: %s\n", output_filepath.c_str());
            return;
        }

        output_file.write(reinterpret_cast<const char *>(&header), sizeof(DDSHeader));

        GPUEndianSwapTexture(buffer, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

        // Calculate row pitch based on format
        UINT rowPitch;

        switch (format)
        {
        case GPUTEXTUREFORMAT_DXT1:
            rowPitch = (width / 4) * 8; // 8 bytes per 4x4 block
            break;
        case GPUTEXTUREFORMAT_DXT2_3:
        case GPUTEXTUREFORMAT_DXT4_5:
        case GPUTEXTUREFORMAT_DXN:
            rowPitch = (width / 4) * 16; // 16 bytes per 4x4 block
            break;
        case GPUTEXTUREFORMAT_8:
            rowPitch = width; // 1 byte per pixel
            break;
        case GPUTEXTUREFORMAT_8_8:
            rowPitch = width * 2; // 2 bytes per pixel
            break;
        case GPUTEXTUREFORMAT_8_8_8_8:
            rowPitch = width * 4; // 4 bytes per pixel
            break;
        default:
            rowPitch = width * 4; // Default to 4 bytes per pixel
            break;
        }

        // Create a buffer for linear texture data
        std::vector<uint8_t> linearData(buffer.size());
        std::vector<uint8_t> bufferAsUint8(buffer.begin(), buffer.end());

        // Convert tiled texture to linear layout
        XGUntileTextureLevel(width,                      // Width
                             height,                     // Height
                             0,                          // Level (base level)
                             static_cast<DWORD>(format), // GpuFormat
                             0,                          // Flags (no special flags)
                             linearData.data(),          // pDestination (linear output)
                             rowPitch,                   // RowPitch
                             nullptr,                    // pPoint (no offset)
                             bufferAsUint8.data(),       // pSource (tiled input)
                             nullptr                     // pRect (entire texture)
        );

        output_file.write(reinterpret_cast<const char *>(linearData.data()), linearData.size());
        output_file.close();

        Com_Printf(CON_CHANNEL_CONSOLEONLY, "Dumped highmip file: %s\n", output_filepath.c_str());
    }
}

void Image_Replace_2D(GfxImage *image, const DDSImage &ddsImage)
{
    if (image->mapType != MAPTYPE_2D)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' is not a 2D map!\n", image->name);
        return;
    }

    // Get base texture layout
    UINT baseAddress, baseSize, mipAddress, mipSize;

    XGGetTextureLayout(image->texture.basemap, &baseAddress, &baseSize, 0, 0, 0, &mipAddress, &mipSize, 0, 0, 0);

    XGTEXTURE_DESC TextureDesc;
    XGGetTextureDesc(image->texture.basemap, 0, &TextureDesc);

    UINT mipTailBaseLevel =
        XGGetMipTailBaseLevel(TextureDesc.Width, TextureDesc.Height, XGIsBorderTexture(image->texture.basemap));

    UINT ddsOffset = 0;

    for (UINT mipLevel = 0; mipLevel < mipTailBaseLevel; mipLevel++)
    {
        UINT widthInBlocks = max(1, TextureDesc.WidthInBlocks >> mipLevel);
        UINT rowPitch = widthInBlocks * TextureDesc.BytesPerBlock;
        // UINT levelSize = rowPitch * heightInBlocks;
        UINT ddsMipLevelSize =
            CalculateMipLevelSize(image->width, image->height, mipLevel,
                                  static_cast<GPUTEXTUREFORMAT>(image->texture.basemap->Format.DataFormat));

        if (ddsMipLevelSize == 0)
        {
            DbgPrint("  [ERROR] Unsupported format %d for mip level %u! Skipping...\n",
                     image->texture.basemap->Format.DataFormat, mipLevel);
            break;
        }

        // Ensure we're not reading out of bounds
        if (ddsOffset + ddsMipLevelSize > ddsImage.data.size())
        {
            DbgPrint("  [ERROR] Mip Level %u exceeds DDS data size! Skipping...\n", mipLevel);
            break;
        }

        std::vector<uint8_t> levelData(ddsImage.data.begin() + ddsOffset,
                                       ddsImage.data.begin() + ddsOffset + ddsMipLevelSize);

        GPUEndianSwapTexture(levelData, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

        DbgPrint("Image_Replace_2D: Mip Level %d - Row Pitch=%u\n", mipLevel, rowPitch);

        UINT address = baseAddress;
        if (mipLevel > 0)
        {
            UINT mipLevelOffset = XGGetMipLevelOffset(image->texture.basemap, 0, mipLevel);
            address = mipAddress + mipLevelOffset;
        }

        // Guard: some resident images have only the base level (no mip chain, mipAddress==0).
        // Writing a sub-mip to a null target address freezes the GPU. Stop the mip loop
        // instead of writing into null (the base level has already been replaced).
        if (mipLevel > 0 && (mipAddress == 0 || address == 0))
        {
            DbgPrint("Image_Replace_2D: mip %d target is null (resident has no mip chain); stopping.\n", mipLevel);
            break;
        }

        DbgPrint("Image_Replace_2D: Writing mip level %d to address 0x%08X - levelSize=%u\n", mipLevel, address,
                 ddsMipLevelSize);

        // // Write the base level
        XGTileTextureLevel(TextureDesc.Width, TextureDesc.Height, mipLevel, image->texture.basemap->Format.DataFormat,
                           XGTILE_NONPACKED,                  // Use non-packed mode (likely required for this texture)
                           reinterpret_cast<void *>(address), // Destination (tiled GPU memory for Base)
                           nullptr,                           // No offset (tile the whole image)
                           levelData.data(),                  // Source mip level data
                           rowPitch,                          // Row pitch of source image (should match DDS format)
                           nullptr                            // No subrectangle (tile the full image)
        );

        ddsOffset += ddsMipLevelSize;
    }
}

void Image_Replace_Cube(GfxImage *image, const DDSImage &ddsImage)
{
    if (image->mapType != MAPTYPE_CUBE)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' is not a cube map!\n", image->name);
        return;
    }

    const GPUTEXTUREFORMAT format = static_cast<GPUTEXTUREFORMAT>(image->texture.basemap->Format.DataFormat);

    // Check can we get the base size here and /6 for face size
    unsigned int face_size = 0;
    unsigned int rowPitch = 0;

    switch (format)
    {
    case GPUTEXTUREFORMAT_DXT1:
        face_size = (image->width / 4) * (image->height / 4) * 8;
        rowPitch = (image->width / 4) * 8; // 8 bytes per 4x4 block
        break;
    case GPUTEXTUREFORMAT_8_8_8_8:
        face_size = image->width * image->height * 4;
        rowPitch = image->width * 4; // 4 bytes per pixel
        break;
    default:
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' has unsupported format %d!\n", image->name, format);
        return;
    }

    for (int i = 0; i < 6; i++)
    {
        const unsigned char *face_pixels = ddsImage.data.data() + (i * face_size);

        // Create a buffer for the tiled texture data
        std::vector<uint8_t> tiledData(face_size);

        // Convert the linear texture to tiled format using XGTileTextureLevel
        XGTileTextureLevel(image->width,               // Width
                           image->height,              // Height
                           0,                          // Level (base level)
                           static_cast<DWORD>(format), // GpuFormat
                           0,                          // Flags (no special flags)
                           tiledData.data(),           // pDestination (tiled output)
                           nullptr,                    // pPoint (no offset)
                           face_pixels,                // pSource (linear input)
                           rowPitch,                   // RowPitch
                           nullptr                     // pRect (entire texture)
        );

        GPUEndianSwapTexture(tiledData, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

        // Copy the data to the image
        memcpy(image->pixels + (i * face_size), tiledData.data(), face_size);
    }
}

// v217 PERF: the loose-file override probed the HOST disk for every image and
// every highmip stream, even though the mod ships only a handful of overrides.
// On Xenia each miss is a HostPathDevice::ResolvePath (host filesystem lookup)
// -- thousands per session, continuous during play (the heat / frame-drop
// cause). Scan each override folder ONCE into a set; skip the host I/O for any
// asset not present. Mod folder is static per session, so scan-once is correct.
static std::unordered_set<std::string> s_imgOverrideSet;
static bool s_imgOverrideScanned = false;
static std::unordered_set<std::string> s_highmipOverrideSet;
static bool s_highmipOverrideScanned = false;

static bool LooseOverrideExists(const char *subfolder, const std::string &assetName,
                                std::unordered_set<std::string> &cache, bool &scanned)
{
    if (!scanned)
    {
        scanned = true;
        std::vector<std::string> files =
            filesystem::list_files_in_directory(Config::GetModBasePath() + "\\" + subfolder);
        for (size_t i = 0; i < files.size(); ++i)
        {
            const std::string &f = files[i];
            if (f.size() > 4 && f.substr(f.size() - 4) == ".dds")
                cache.insert(f.substr(0, f.size() - 4));
        }
    }
    return cache.find(assetName) != cache.end();
}

void Image_Replace(GfxImage *image)
{
    // v217: skip the host file_exists unless a loose override exists for this image.
    if (!LooseOverrideExists("images", std::string(image->name), s_imgOverrideSet, s_imgOverrideScanned))
        return;
    const std::string replacement_base_dir = Config::GetModBasePath() + "\\images";
    const std::string replacement_path = replacement_base_dir + "\\" + image->name + ".dds";

    if (!filesystem::file_exists(replacement_path))
    {
        Com_PrintError(CON_CHANNEL_ERROR, "File does not exist: %s\n", replacement_path.c_str());
        return;
    }

    DDSImage ddsImage = ReadDDSFile(replacement_path.c_str());
    if (ddsImage.data.empty())
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Failed to load DDS file: %s\n", replacement_path.c_str());
        return;
    }

    if (image->width != ddsImage.header.width || image->height != ddsImage.header.height)
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' dimensions do not match DDS file: %s\n", image->name,
                       replacement_path.c_str());
        return;
    }

    GPUTEXTUREFORMAT ddsFormat;
    switch (ddsImage.header.pixelFormat.fourCC)
    {
    case DXT1_FOURCC:
        ddsFormat = GPUTEXTUREFORMAT_DXT1;
        break;
    case DXT3_FOURCC:
        ddsFormat = GPUTEXTUREFORMAT_DXT2_3;
        break;
    case DXT5_FOURCC:
        ddsFormat = GPUTEXTUREFORMAT_DXT4_5;
        break;
    case DXN_FOURCC:
        ddsFormat = GPUTEXTUREFORMAT_DXN;
        break;
    default:
        // Uncompressed A8R8G8B8 carries no fourCC; identify it by the RGB flag + 32bpp.
        // Lets us reskin ARGB UI textures (logo_cod2 wordmark) the DXT path can't touch.
        if ((ddsImage.header.pixelFormat.flags & DDPF_RGB) && ddsImage.header.pixelFormat.rgbBitCount == 32)
        {
            ddsFormat = GPUTEXTUREFORMAT_8_8_8_8;
            break;
        }
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' has an unsupported DDS format: 0x%X\n", image->name,
                       ddsImage.header.pixelFormat.fourCC);
        return;
    }

    if (static_cast<uint32_t>(image->texture.basemap->Format.DataFormat) != static_cast<uint32_t>(ddsFormat))
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' format does not match DDS file: Expected %d, Got %d\n",
                       image->name, static_cast<uint32_t>(image->texture.basemap->Format.DataFormat),
                       static_cast<uint32_t>(ddsFormat));
        return;
    }

    if (image->mapType == MAPTYPE_2D)
    {
        Image_Replace_2D(image, ddsImage);
    }
    else if (image->mapType == MAPTYPE_CUBE)
    {
        Image_Replace_Cube(image, ddsImage);
    }
    else
    {
        Com_PrintError(CON_CHANNEL_ERROR, "Image '%s' is not a 2D or cube map!\n", image->name);
        return;
    }
    DbgPrint("[codxe][imgrep] replaced '%s' %ux%u fmt=%d\n", image->name, image->width, image->height,
             static_cast<int>(ddsFormat));
}

// Load-time entry point: called from the asset-link hook for each image as the
// fastfile loads. Replaces the image from images/<name>.dds if one exists
// (Image_Replace no-ops otherwise). Running here means the swap lands before
// the menu ever draws (no vanilla flash) and re-applies on every zone load,
// including returning from a match (no reset). Guards a null basemap in case
// the texture header is not set up yet at link time.
// Zero an image's texture memory -> fully transparent, format-agnostic. Works for
// uncompressed ARGB32 (e.g. logo_cod2) that the DXT-only Image_Replace path cannot
// touch: all-zero texels mean alpha 0 (and RGB 0), invisible under any blend. Tiling
// and endian are irrelevant because zero is zero in every layout.
static void Image_Null(GfxImage *image)
{
    UINT baseAddr = 0, baseSize = 0, mipAddr = 0, mipSize = 0;
    XGGetTextureLayout(image->texture.basemap, &baseAddr, &baseSize, 0, 0, 0, &mipAddr, &mipSize, 0, 0, 0);
    // Zero base + the ENTIRE packed mip tail -> every mip level goes transparent at
    // once. This is why streamed/mipped logos (logo_infinityward_small#0, mips=9) must
    // go through null, not replace: Image_Replace only rewrites the mips present in the
    // replacement DDS (mip 0 for a 1-mip blank) and leaves the lower mips original, so
    // the loadscreen -- which samples a lower mip -- still shows the logo. memset 0
    // across baseSize+mipSize kills them all, format-agnostic (all-zero == alpha 0).
    if (baseAddr != 0 && baseSize != 0)
        memset(reinterpret_cast<void *>(baseAddr), 0x00, baseSize);
    if (mipAddr != 0 && mipSize != 0)
        memset(reinterpret_cast<void *>(mipAddr), 0x00, mipSize);
    DbgPrint("[codxe][imgnull] '%s' zeroed baseAddr=0x%08X base=%u mipAddr=0x%08X mip=%u\n",
             image->name, baseAddr, baseSize, mipAddr, mipSize);
}

// One-time by-name sweep for .null-marked images that are resident BEFORE codxe
// attaches (like the guns in the weapon hook) and so never re-link through this
// hook -- the per-link path below can't catch them. Scan images/*.null once, then
// on each image link try DB_FindXAssetEntry for any name not yet zeroed and null it.
// Removed once done (these load once and do not reload; images that DO re-link are
// handled directly per-link, which also re-applies after a match).
static void Image_Null_Sweep()
{
    static std::vector<std::string> s_pendingNull;
    static bool s_scanned = false;
    if (!s_scanned)
    {
        s_scanned = true;
        std::vector<std::string> files = filesystem::list_files_in_directory(Config::GetModBasePath() + "\\images");
        const std::string ext = ".null";
        for (size_t i = 0; i < files.size(); ++i)
            if (files[i].size() > ext.size() &&
                files[i].compare(files[i].size() - ext.size(), ext.size(), ext) == 0)
                s_pendingNull.push_back(files[i].substr(0, files[i].size() - ext.size()));
    }
    for (size_t i = 0; i < s_pendingNull.size();)
    {
        auto entry = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, s_pendingNull[i].c_str());
        GfxImage *img = (entry != nullptr) ? entry->entry.asset.header.image : nullptr;
        if (img != nullptr && img->texture.basemap != nullptr)
        {
            Image_Null(img);
            DbgPrint("[codxe][imgnull] swept '%s'\n", s_pendingNull[i].c_str());
            s_pendingNull.erase(s_pendingNull.begin() + i);
        }
        else
        {
            ++i;
        }
    }
}

void Image_Replace_OnLink(GfxImage *image)
{
    if (image != nullptr && image->texture.basemap != nullptr)
    {
        // "<name>.null" marker -> zero the texture (transparent). Format-agnostic, so
        // it nulls ARGB32 logos (logo_cod2) the DXT Image_Replace path cannot handle.
        const std::string nullMarker = Config::GetModBasePath() + "\\images\\" + image->name + ".null";
        if (filesystem::file_exists(nullMarker))
            Image_Null(image);
        else
            Image_Replace(image);
    }
    // Also catch .null images that loaded before codxe attached (never link here).
    Image_Null_Sweep();
}

// ---------------------------------------------------------------------------
// Early boot pass.
//
// Problem: ui.ff (logo_cod2 etc.) can be resident before codxe attaches, so
// those images never pass through DB_LinkXAssetEntry_Hook, and the first
// CG_RegisterGraphics fires seconds after the shell already drew them. The
// stock logo is visible at loadup until then.
//
// Fix: mpsp's Com_sprintf_Hook (hottest early hook, fires from first boot
// frames) drives this pass. It scans images/ once for *.null and *.dds work
// items, then polls DB_FindXAssetEntry for each pending name and nulls or
// replaces the image the moment it becomes resident -- before the shell can
// draw it. Disarms itself when both lists drain, or when the first
// CG_RegisterGraphics runs (from then on the CG pass + link hook own it).
//
// Threading: file-scope statics (XDK MSVC has no thread-safe magic statics),
// Interlocked busy-flag against concurrent Com_sprintf callers, and a /16
// call throttle to keep the hot path to one flag test. DB_FindXAssetEntry off
// the render thread has precedent (highmip stream hook).
// ---------------------------------------------------------------------------
static bool s_earlyDone = false;
static bool s_earlyScanned = false;
static unsigned int s_earlyCalls = 0;
static volatile long s_earlyBusy = 0;
static std::vector<std::string> s_earlyPendingNull;
static std::vector<std::string> s_earlyPendingDds;

void Image_EarlyBootPass()
{
    if (s_earlyDone)
        return;
    if ((++s_earlyCalls & 15) != 0) // throttle: run every 16th call
        return;
    if (InterlockedCompareExchange(&s_earlyBusy, 1, 0) != 0)
        return;

    if (!s_earlyScanned)
    {
        s_earlyScanned = true;
        const std::string base = Config::GetModBasePath();
        if (base.empty())
        {
            // No active mod -> nothing to theme, disarm for good.
            s_earlyDone = true;
            s_earlyBusy = 0;
            return;
        }
        std::vector<std::string> files = filesystem::list_files_in_directory(base + "\\images");
        for (size_t i = 0; i < files.size(); ++i)
        {
            const std::string &f = files[i];
            if (f.size() > 5 && f.compare(f.size() - 5, 5, ".null") == 0)
                s_earlyPendingNull.push_back(f.substr(0, f.size() - 5));
            else if (f.size() > 4 && f.compare(f.size() - 4, 4, ".dds") == 0)
                s_earlyPendingDds.push_back(f.substr(0, f.size() - 4));
        }
        DbgPrint("[codxe][imgearly] armed: %u null, %u dds pending\n",
                 (unsigned int)s_earlyPendingNull.size(), (unsigned int)s_earlyPendingDds.size());
    }

    for (size_t i = 0; i < s_earlyPendingNull.size();)
    {
        auto entry = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, s_earlyPendingNull[i].c_str());
        GfxImage *img = (entry != nullptr) ? entry->entry.asset.header.image : nullptr;
        if (img != nullptr && img->texture.basemap != nullptr)
        {
            Image_Null(img);
            DbgPrint("[codxe][imgearly] nulled '%s'\n", s_earlyPendingNull[i].c_str());
            s_earlyPendingNull.erase(s_earlyPendingNull.begin() + i);
        }
        else
        {
            ++i;
        }
    }

    for (size_t i = 0; i < s_earlyPendingDds.size();)
    {
        auto entry = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, s_earlyPendingDds[i].c_str());
        GfxImage *img = (entry != nullptr) ? entry->entry.asset.header.image : nullptr;
        if (img != nullptr && img->texture.basemap != nullptr)
        {
            Image_Replace(img);
            DbgPrint("[codxe][imgearly] replaced '%s'\n", s_earlyPendingDds[i].c_str());
            s_earlyPendingDds.erase(s_earlyPendingDds.begin() + i);
        }
        else
        {
            ++i;
        }
    }

    if (s_earlyPendingNull.empty() && s_earlyPendingDds.empty())
    {
        s_earlyDone = true;
        DbgPrint("[codxe][imgearly] done, disarmed\n");
    }

    s_earlyBusy = 0;
}

void Load_images()
{
    const int MAX_IMAGES = 2048;
    XAssetHeader assets[MAX_IMAGES];
    const auto count = DB_GetAllXAssetOfType_FastFile(ASSET_TYPE_IMAGE, assets, MAX_IMAGES);
    for (int i = 0; i < count; i++)
    {
        GfxImage *image = assets[i].image;
        Image_Replace(image);
    }
}

// True once the shell background image is loaded. Used to fire the front-end
// replace on the earliest frame the menu images exist, so the menu never
// renders one vanilla frame before the swap.
bool Frontend_images_resident()
{
    return DB_FindXAssetEntry(ASSET_TYPE_IMAGE, "bg_back") != nullptr;
}

// Diagnostic: dump every resident image's spec (name/dims/format/miptype/mips)
// to a text file. Metadata is always present even when pixels are null (the
// reason imagedump produces nothing on 360), so this works on the shell too.
// Written from the shell hook so we can read exact specs without a console.
void Write_image_manifest()
{
    const int MAX_IMAGES = 4096;
    static XAssetHeader assets[MAX_IMAGES];
    const auto count = DB_GetAllXAssetOfType_FastFile(ASSET_TYPE_IMAGE, assets, MAX_IMAGES);

    std::string path = Config::GetModBasePath();
    path += "\\image_manifest.txt";

    std::ofstream out(path, std::ios::out | std::ios::trunc);
    const bool fileOk = out.is_open();
    DbgPrint("[codxe][imglist] BEGIN count=%d file=%d path=%s\n", count, (int)fileOk, path.c_str());
    if (fileOk)
        out << "name\twidth\theight\tformat\tmaptype\tmiplevels\n";
    for (int i = 0; i < count; i++)
    {
        GfxImage *image = assets[i].image;
        if (!image || !image->name)
            continue;
        const char *fmt = "UNKNOWN";
        int mips = 0;
        if (image->texture.basemap)
        {
            switch (image->texture.basemap->Format.DataFormat)
            {
            case GPUTEXTUREFORMAT_DXT1: fmt = "DXT1"; break;
            case GPUTEXTUREFORMAT_DXT2_3: fmt = "DXT2_3"; break;
            case GPUTEXTUREFORMAT_DXT4_5: fmt = "DXT4_5"; break;
            case GPUTEXTUREFORMAT_DXN: fmt = "DXN"; break;
            case GPUTEXTUREFORMAT_8: fmt = "8"; break;
            case GPUTEXTUREFORMAT_8_8: fmt = "8_8"; break;
            case GPUTEXTUREFORMAT_8_8_8_8: fmt = "8_8_8_8"; break;
            default: fmt = "OTHER"; break;
            }
            mips = image->texture.basemap->GetLevelCount();
        }
        else
        {
            fmt = "NOBASE";
        }
        if (fileOk)
            out << image->name << "\t" << image->width << "\t" << image->height << "\t"
                << fmt << "\t" << (int)image->mapType << "\t" << mips << "\n";

        // Log EVERY image (name/dims/format) so we can locate the real main-menu
        // wordmark asset (it is not logo_cod2). Terse to keep each line short.
        DbgPrint("[codxe][imglist] %s %dx%d %s mips=%d\n",
                 image->name, image->width, image->height, fmt, mips);
    }
    DbgPrint("[codxe][imglist] END\n");
    if (fileOk)
        out.close();
}

Detour CG_RegisterGraphics_Detour;

// [ProMod] Firing-glow kill. worldFlashEffect = weaponDef+0x168 (the pointer
// right after viewFlash 0x164, right before the shell-eject block the engine
// reads at 0x16C/0x170/0x174 -- confirmed via the shell fn 822ED970). viewFlash
// (0x164) is read live by the viewmodel renderer, but worldFlash appears to be
// consumed at weapon registration, exactly like PC where only blanking the
// field in the FILE before registration removes the glow.
//
// This Detour runs per map and reaches every resident gun in place (same as
// Load_images). The first attempt blanked only BEFORE the original and logged
// nothing -- the weapon count at 0x85027498 is still 0 that early (weapons are
// not registered into bg_weaponDefs yet). So we now blank BOTH pre and post and
// log the count at each, to pin where the array fills: the "post" pass runs
// after registration (count valid) and holds the field at 0 for the whole map.
static void BlankWorldFlash(const char *when)
{
    unsigned int count = *reinterpret_cast<volatile unsigned int *>(0x85027498u);
    DbgPrint("[ProMod] BlankWorldFlash(%s): weaponCount=%u\n", when, count);
    if (count > 2047u)
        count = 2047u;
    unsigned int *const defs = reinterpret_cast<unsigned int *>(0x823B9F60u);
    unsigned int logged = 0u;
    for (unsigned int i = 1u; i <= count; ++i)
    {
        const unsigned int wd = defs[i];
        if (wd == 0u)
            continue;
        const char *nm = *reinterpret_cast<const char *const volatile *>(wd);
        // 0x164 viewFlashEffect -- the first-person firing glow. PC proved that
        // blanking THIS field (at registration, before the renderer caches it)
        // removes the glow; the per-frame cg.cpp null landed too late, and the
        // mpsp DB_LinkXAssetEntry sweep never reaches the guns. Null it here.
        volatile unsigned int *vf = reinterpret_cast<volatile unsigned int *>(wd + 0x164u);
        if (*vf != 0u && logged < 8u)
        {
            DbgPrint("[ProMod] viewFlash 0x164 blank (%s): '%s' (was 0x%08X)\n", when, nm ? nm : "?", *vf);
            ++logged;
        }
        *vf = 0u;
        // 0x168 worldFlashEffect -- third-person flash (unchanged behaviour).
        volatile unsigned int *wf = reinterpret_cast<volatile unsigned int *>(wd + 0x168u);
        if (*wf != 0u && logged < 8u)
        {
            DbgPrint("[ProMod] worldFlash 0x168 blank (%s): '%s' (was 0x%08X)\n", when, nm ? nm : "?", *wf);
            ++logged;
        }
        *wf = 0u;
    }
}
// ---------------------------------------------------------------------------
// [ProMod] CoD2 SD announcer: retarget the 12 stock 1mc announcer aliases
// (RU/AB/UK/US x bomb_planted / bomb_defused / hq_destroyed) to loose XMA
// files in the active mod's sound\ folder. GSC already plays these aliases
// (playPlantSound / playDefuseSound / playDestroySound in _globallogic).
//
// Engine evidence (tu4_default_mp.xex, Ghidra):
// - snd_alias_list_t = { const char *name; alias *head; int count },
//   sizeof(alias) = 0x5C, alias+0x10 = SoundFile*   (fn 0x821D5BB8, 0x821BC718)
// - SoundFile = { u8 type; u8 exists; pad[2]; StreamFileName at +4 }
//   (0x821BC718 reads exists at +1, copies stream name from +4 via 0x821CC0F8)
// - StreamFileName (asset side, loose) = { u32 packfileIndex; const char *dir;
//   const char *name }. packfileIndex 0 (or -1) = loose; runtime path is
//   sprintf("%s\%s", dir, name) then open sprintf("%s\%s.xma", base, that)
//   (fns 0x821CC0F8, 0x821CC498; fmts 0x8207b744 "%s\%s.xma", 0x8207b73c).
// - Loose file must be RIFF/WAVE with fmt (XMA1 tag 0x165, mono), seek, data
//   and the IW-custom IWXI chunk, first u32 = total samples
//   (RIFF walker 0x821BD3F0 requires all five; IWXI parser 0x821BD640).
// ---------------------------------------------------------------------------
namespace SndHijack
{
struct XSndFileStream // SoundFile with loose stream target, xenon layout
{
    unsigned char type;   // 1 = loaded, 2 = streamed
    unsigned char exists; // checked at play time (0x821BC718)
    unsigned char pad[2];
    unsigned int packfileIndex; // 0 = loose file relative to game root
    const char *dir;            // "%s\%s" -> dir\name
    const char *name;           // no extension, engine appends .xma
};

struct XSndAliasList
{
    const char *aliasName;
    unsigned char *head; // alias array, stride 0x5C, SoundFile* at +0x10
    int count;
};

// dir passed to the engine, relative to the game root device. Built once from
// the active mod path ("game:\_codxe\mods\<mod>" -> "_codxe\mods\<mod>\sound").
static char s_soundDir[128];
// Alias -> loose file mapping (see table below for the carrier rationale).
struct AliasTarget
{
    const char *alias;
    const char *file;
    // Some aliases are LOADED sounds (type 1, PCM held in memory) rather than
    // streamed (type 2). The loose-file swap only works on streamed sounds, so
    // for these we flip the SoundFile to streamed and point it at our file.
    // Only set this where the log reported "type=1, skipped".
    bool forceStream;
};

static const AliasTarget s_aliases[] = {
    // bomb_planted/bomb_defused streams are loaded in SD (the gametype uses
    // them), so all four prefixes play. Factions are locked marines(US)/
    // opfor(AB), so leaderDialog only ever emits the US_ and AB_ prefixes.
    // RU_ (ussr) and UK_ (sas) are dead prefixes -> RU_1mc_bomb_planted is a
    // loaded-but-unused carrier for destroyed.xma. (bomb_taken was resident but
    // its stream is NOT loaded in SD -- Sabotage-only -- so it played silent.)
    // Plant family is left ENTIRELY on planted.xma -- plant can never play the
    // destroyed line. The carrier lives in the DEFUSE family on the dead RU
    // (ussr) prefix: bomb_defused's stream is loaded from round 1 (SD uses it),
    // RU is never emitted by leaderDialog under the locked marines/opfor
    // factions, and playDefuseSound excludes RU. Defuse and destroy are also
    // mutually exclusive per round, so there is no path for defuse to play it.
    {"US_1mc_bomb_planted", "planted", false},
    {"AB_1mc_bomb_planted", "planted", false},
    {"UK_1mc_bomb_planted", "planted", false},
    {"RU_1mc_bomb_planted", "planted", false},
    // US_1mc_bomb_defused defaults to defused.xma, but it is RUNTIME-retargeted
    // by bw_snd_retarget() (below): defuse points it at defused.xma, the bomb
    // explosion points it at destroyed.xma. Same alias, so it stays loaded (SD
    // plays it every game); defuse and destroy never collide in a round.
    {"US_1mc_bomb_defused", "defused", false},
    {"AB_1mc_bomb_defused", "defused", false},
    {"UK_1mc_bomb_defused", "defused", false},
    {"RU_1mc_bomb_defused", "defused", false},
    // Round-end announcer voices -> destroyed.xma. Must be swapped at map load
    // (here), NOT at runtime: retargeting a sound whose stream is already set
    // up produces silence, while a map-load swap streams correctly. The native
    // announcer in _globallogic endGame plays these at round end, so both the
    // win and loss lines say "objective destroyed".
    {"US_1mc_encourage_win", "destroyed", false},
    {"AB_1mc_encourage_win", "destroyed", false},
    {"US_1mc_encourage_lost", "destroyed", false},
    {"AB_1mc_encourage_lost", "destroyed", false},
    // Bomb plant/defuse ACTION sounds (the mechanical beeps played while
    // planting/defusing) -- distinct from the 1mc announcer voices above.
    // sd.gsc plays these via playSoundOnPlayers("mp_bomb_plant"/"mp_bomb_defuse").
    // NOTE: these only swap if the alias is a STREAMED sound (type 2). If the
    // log reports "type=N, skipped" they are loaded (in-memory) sounds and the
    // loose-file hijack cannot replace them.
    // DISABLED (forceStream=false -> skipped, SoundFile left untouched).
    // These are LOADED sounds (type 1). Flipping them to streamed applied fine
    // at map load but FROZE the game the moment the sound played -- loaded and
    // streamed SoundFiles are not interchangeable, so overwriting the loaded
    // pointer with a file path corrupts playback. Replacing these needs the
    // in-memory PCM overwritten instead, not the loose-file path.
    {"MP_bomb_plant", "MP_plant", false},
    {"MP_bomb_defuse", "MP_defuse", false},
};

// Build s_soundDir ("<mod-rel>\\sound") once. Returns false if no active mod.
static bool EnsureSoundDir()
{
    if (s_soundDir[0] != '\0')
        return true;
    const std::string base = Config::GetModBasePath();
    if (base.empty())
        return false;
    // Strip the device prefix ("game:\") -- the engine prepends the game root.
    size_t start = base.find(":\\");
    start = (start == std::string::npos) ? 0 : start + 2;
    std::string dir = base.substr(start) + "\\sound";
    if (dir.size() >= sizeof(s_soundDir))
        return false;
    memcpy(s_soundDir, dir.c_str(), dir.size() + 1);
    DbgPrint("[codxe][sndrep] sound dir: '%s'\n", s_soundDir);
    return true;
}

// Remember each SoundFile's factory stream target the first time we touch it,
// so "restore" can put it back (used to make the round-end voices play
// destroyed.xma only on a destroy round, then revert for normal round ends).
struct SavedStream
{
    XSndFileStream *sf;
    unsigned int packfileIndex;
    const char *dir;
    const char *name;
    unsigned char exists;
};
static SavedStream s_saved[128];
static int s_savedCount = 0;

static SavedStream *FindSaved(XSndFileStream *sf)
{
    for (int i = 0; i < s_savedCount; ++i)
        if (s_saved[i].sf == sf)
            return &s_saved[i];
    return nullptr;
}

// Point one alias's streamed SoundFile(s) at "<sound>\<file>.xma", OR, when
// `file` == "restore", put them back to their factory stream. `file` must be a
// persistent string (the engine reads it later when streaming); callers pass a
// string literal. On first touch of a SoundFile we snapshot its original fields.
static void RetargetOne(const char *aliasName, const char *file)
{
    if (!EnsureSoundDir())
        return;
    auto entry = DB_FindXAssetEntry(ASSET_TYPE_SOUND, aliasName);
    if (entry == nullptr)
    {
        DbgPrint("[codxe][sndrep] alias '%s' not resident\n", aliasName);
        return;
    }
    XSndAliasList *list = reinterpret_cast<XSndAliasList *>(entry->entry.asset.header.image);
    if (list == nullptr || list->head == nullptr)
        return;
    const bool restore = (strcmp(file, "restore") == 0);
    const bool nullify = (strcmp(file, "null") == 0);
    for (int a = 0; a < list->count; ++a)
    {
        XSndFileStream *sf = *reinterpret_cast<XSndFileStream **>(list->head + a * 0x5C + 0x10);
        if (sf == nullptr || sf->type != 2)
            continue;

        SavedStream *sv = FindSaved(sf);
        if (sv == nullptr && s_savedCount < 128)
        {
            sv = &s_saved[s_savedCount++];
            sv->sf = sf;
            sv->packfileIndex = sf->packfileIndex;
            sv->dir = sf->dir;
            sv->name = sf->name;
            sv->exists = sf->exists;
        }

        if (nullify)
        {
            // Mark the stream absent -> the play path skips it (no sound, no
            // stream fetch, so no hitch). Used to mute the round-end voices on
            // non-destroy round ends.
            sf->exists = 0;
        }
        else if (restore)
        {
            if (sv != nullptr)
            {
                sf->packfileIndex = sv->packfileIndex;
                sf->dir = sv->dir;
                sf->name = sv->name;
                sf->exists = sv->exists;
            }
        }
        else
        {
            sf->packfileIndex = 0;
            sf->dir = s_soundDir;
            sf->name = file;
            sf->exists = 1;
        }
    }
}

static void Apply()
{
    if (!EnsureSoundDir())
        return;

    for (size_t i = 0; i < sizeof(s_aliases) / sizeof(s_aliases[0]); ++i)
    {
        const char *aliasName = s_aliases[i].alias;
        auto entry = DB_FindXAssetEntry(ASSET_TYPE_SOUND, aliasName);
        if (entry == nullptr)
        {
            DbgPrint("[codxe][sndrep] alias '%s' not resident\n", aliasName);
            continue;
        }
        // XAssetHeader has no snd member in our structs; the header is a
        // pointer union, so reinterpret through the image slot.
        XSndAliasList *list = reinterpret_cast<XSndAliasList *>(entry->entry.asset.header.image);
        if (list == nullptr || list->head == nullptr)
            continue;

        for (int a = 0; a < list->count; ++a)
        {
            XSndFileStream *sf = *reinterpret_cast<XSndFileStream **>(list->head + a * 0x5C + 0x10);
            if (sf == nullptr)
                continue;
            if (sf->type != 2) // only streamed sounds carry a StreamFileName
            {
                if (!s_aliases[i].forceStream)
                {
                    DbgPrint("[codxe][sndrep] '%s'[%d] type=%d, skipped\n", aliasName, a, (int)sf->type);
                    continue;
                }
                // Loaded sound: convert to streamed so the loose-file path is
                // used. The stream fields below overwrite the loaded-sound
                // pointer in the same union.
                DbgPrint("[codxe][sndrep] '%s'[%d] type=%d -> forcing streamed\n", aliasName, a, (int)sf->type);
                sf->type = 2;
            }
            if (sf->name != nullptr && sf->dir == s_soundDir)
                continue; // already ours (idempotent across map loads)

            sf->packfileIndex = 0;
            sf->dir = s_soundDir;
            sf->name = s_aliases[i].file;
            sf->exists = 1;
            DbgPrint("[codxe][sndrep] '%s'[%d] -> %s\\%s.xma\n", aliasName, a, s_soundDir, sf->name);
        }
    }
}
} // namespace SndHijack

// GSC: bw_snd_retarget(<aliasName>, <file>)
// Runtime-point a streamed announcer alias at one of our loose XMAs. `file` is
// mapped to a persistent literal (the engine reads the name later when it
// streams). Used to switch US_1mc_bomb_defused between defused.xma (on defuse)
// and destroyed.xma (on bomb explosion) -- the two never happen in one round,
// and the alias stays loaded because SD plays it every game.
static void GScr_bw_snd_retarget()
{
    if (Scr_GetNumParam() != 2)
    {
        Scr_Error("Usage: bw_snd_retarget(<alias>, <file>)");
        return;
    }
    const char *alias = Scr_GetString(0);
    const char *file = Scr_GetString(1);
    const char *lit = nullptr;
    if (strcmp(file, "planted") == 0)
        lit = "planted";
    else if (strcmp(file, "defused") == 0)
        lit = "defused";
    else if (strcmp(file, "destroyed") == 0)
        lit = "destroyed";
    else if (strcmp(file, "restore") == 0)
        lit = "restore";
    else if (strcmp(file, "null") == 0)
        lit = "null";
    else
    {
        Scr_Error("bw_snd_retarget: file must be planted|defused|destroyed|restore|null");
        return;
    }
    SndHijack::RetargetOne(alias, lit);
    DbgPrint("[codxe][sndrep] runtime retarget '%s' -> %s.xma\n", alias, lit);
}


void CG_RegisterGraphics_Hook(int localClientNum, const char *mapname)
{
    BlankWorldFlash("pre");
    CG_RegisterGraphics_Detour.GetOriginal<decltype(CG_RegisterGraphics)>()(localClientNum, mapname);

    // First CG registration: the bulk pass below + the link hook own image
    // theming from here on. Disarm the early boot pass (its remaining pending
    // names are map images that were never going to be resident on the shell).
    s_earlyDone = true;
    BlankWorldFlash("post");
    Load_images();
    SndHijack::Apply();
}

bool R_StreamLoadHighMipReplacement(const char *filename, unsigned int bytesToRead, unsigned __int8 *outData)
{
    std::string asset_name = extract_filename(filename);
    // v217: skip host I/O + DB lookup unless a loose highmip override exists.
    if (!LooseOverrideExists("highmip", asset_name, s_highmipOverrideSet, s_highmipOverrideScanned))
        return false;
    const bool diagLogo = asset_name.find("logo") != std::string::npos;
    if (diagLogo)
        DbgPrint("[codxe][himip] stream req '%s' bytesToRead=%u\n", asset_name.c_str(), bytesToRead);
    auto asset = DB_FindXAssetEntry(ASSET_TYPE_IMAGE, asset_name.c_str());

    if (!asset)
    {
        return false;
    }

    auto image = asset->entry.asset.header.image;

    // Use new ConfigModule API
    std::string replacement_path = Config::GetModBasePath() + "\\highmip" + "\\" + asset_name + ".dds";
    std::ifstream file(replacement_path, std::ios::binary | std::ios::ate);
    if (!file)
    {
        return false;
    }

    std::streamsize file_size = file.tellg();
    file.seekg(0, std::ios::beg);
    if (diagLogo)
        DbgPrint("[codxe][himip] '%s' FOUND file=%d data=%d bytesToRead=%u match=%d\n",
                 asset_name.c_str(), (int)file_size, (int)(file_size - 0x80), bytesToRead,
                 (int)((file_size - 0x80) == (std::streamsize)bytesToRead));

    if (file_size - 0x80 != bytesToRead) // 0x80 is the size of the DDS header
    {
        Com_PrintError(CON_CHANNEL_ERROR, "R_StreamLoadHighMipReplacement: File size mismatch: %s\n", replacement_path);
        return false;
    }

    std::vector<unsigned char> ddsHeader(0x80);
    file.read(reinterpret_cast<char *>(ddsHeader.data()), 0x80);

    // TODO: check if file is DDS and has correct format and dimensions

    std::vector<unsigned char> buffer;
    buffer.resize(static_cast<size_t>(bytesToRead));
    file.read(reinterpret_cast<char *>(buffer.data()), bytesToRead);

    GPUEndianSwapTexture(buffer, static_cast<GPUENDIAN>(image->texture.basemap->Format.Endian));

    XGTEXTURE_DESC textureDesc;
    XGGetTextureDesc(image->texture.basemap, 0, &textureDesc);

    // High mip are 2x the size of the original image
    auto width = image->width * 2;
    auto height = image->height * 2;
    auto rowPitch = textureDesc.RowPitch * 2;

    XGTileTextureLevel(width, height, 0, image->texture.basemap->Format.DataFormat,
                       XGTILE_NONPACKED, // Use non-packed mode (likely required for this texture)
                       outData,          // Destination (tiled GPU memory for Base)
                       nullptr,          // No offset (tile the whole image)
                       buffer.data(),    // Source mip level data
                       rowPitch,         // Row pitch of source image (should match DDS format)
                       nullptr           // No subrectangle (tile the full image)
    );

    return true;
}

Detour R_StreamLoadFileSynchronously_Detour;

int R_StreamLoadFileSynchronously_Hook(const char *filename, unsigned int bytesToRead, unsigned __int8 *outData)
{
    if (R_StreamLoadHighMipReplacement(filename, bytesToRead, outData))
    {
        return 1;
    }

    // Fallback to original path if modified path failed
    return R_StreamLoadFileSynchronously_Detour.GetOriginal<decltype(R_StreamLoadFileSynchronously)>()(
        filename, bytesToRead, outData);
}

image_loader::image_loader()
{
    // Load raw texture replacements from active mod folder
    CG_RegisterGraphics_Detour = Detour(CG_RegisterGraphics, CG_RegisterGraphics_Hook);
    CG_RegisterGraphics_Detour.Install();

    // Load highmip texture replacements from active mod folder
    R_StreamLoadFileSynchronously_Detour = Detour(R_StreamLoadFileSynchronously, R_StreamLoadFileSynchronously_Hook);
    R_StreamLoadFileSynchronously_Detour.Install();

    cmd_function_s *imagedump_VAR = new cmd_function_s;
    Cmd_AddCommandInternal("imagedump", Cmd_imagedump, imagedump_VAR);

    // GSC hook: runtime alias -> loose XMA retarget (defuse/destroy share one
    // loaded alias, US_1mc_bomb_defused, switched per event).
    Scr_AddFunction("bw_snd_retarget", GScr_bw_snd_retarget, 0);
}

image_loader::~image_loader()
{
    CG_RegisterGraphics_Detour.Remove();

    R_StreamLoadFileSynchronously_Detour.Remove();
}
} // namespace mp
} // namespace iw3

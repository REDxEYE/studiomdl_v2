#include "texture_upload.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <format>

#include "game_filesystem.h"

namespace
{
static_assert(std::endian::native == std::endian::little, "VTF fields are read in host order");

template <typename T> T Le(const uint8_t *data)
{
    T value;
    std::memcpy(&value, data, sizeof value);
    return value;
}

struct Format
{
    GLint internal;
    GLenum source;
    int bytes;
    bool compressed;

    std::int64_t size(int w, int h) const
    {
        return compressed ? std::int64_t((w + 3) / 4) * ((h + 3) / 4) * bytes : std::int64_t(w) * h * bytes;
    }
};

Format VtfFormat(uint32_t id, std::string_view path, bool srgb = false)
{
    switch (id) // Source ImageFormat IDs.
    {
    case 0: return {srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, GL_RGBA, 4, false};
    case 2: return {srgb ? GL_SRGB8 : GL_RGB8, GL_RGB, 3, false};
    case 3: return {srgb ? GL_SRGB8 : GL_RGB8, GL_BGR, 3, false};
    case 12: return {srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, GL_BGRA, 4, false};
    case 13: return {srgb ? GL_COMPRESSED_SRGB_S3TC_DXT1_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_RGB, 8, true};
    case 14: return {srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT3_EXT : GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_RGBA, 16, true};
    case 15: return {srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT5_EXT : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_RGBA, 16, true};
    case 16: return {srgb ? GL_SRGB8 : GL_RGB8, GL_BGRA, 4, false};
    case 20: return {srgb ? GL_COMPRESSED_SRGB_ALPHA_S3TC_DXT1_EXT : GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, GL_RGBA, 8, true};
    default: ThrowAssetError(path, std::format("unsupported VTF image format {}", id));
    }
}
} // namespace

int VtfFrameCount(std::string_view bytes)
{
    const auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
    return bytes.size() < 64 || Le<uint32_t>(data) != 0x00465456 ? 0 : Le<uint16_t>(data + 24);
}

uint32_t UploadVtf(GlTexture &texture, std::string_view path, std::string_view bytes, bool srgb, int frame)
{
    const auto *data = reinterpret_cast<const uint8_t *>(bytes.data());
    const auto u32 = [&](int offset) { return Le<uint32_t>(data + offset); };
    const auto u16 = [&](int offset) { return Le<uint16_t>(data + offset); };
    if (bytes.size() < 64 || u32(0) != 0x00465456 || u32(4) != 7 || u32(8) > 5)
        ThrowAssetError(path, "expected a PC VTF 7.0–7.5 header");
    const auto version = u32(8);
    const auto headerSize = u32(12);
    const int width = u16(16), height = u16(18), mipCount = data[56];
    const auto flags = u32(20);
    // TEXTUREFLAGS_ENVMAP: six faces, plus a seventh sphere map before VTF 7.5 unless startFrame is 0xffff (VTFLib's rule).
    const bool cube = flags & 0x4000;
    const int faces = !cube ? 1 : version < 5 && u16(26) != 0xffff ? 7 : 6;
    if (cube != (texture.target() == GlTexture::TargetCubeMap))
        ThrowAssetError(path, cube ? "cube map where a 2D texture is expected" : "2D texture where a cube map is expected");
    // Volume textures are rejected; `frame` selects the animation frame (proxies and $frame choose it).
    const int frames = u16(24);
    if (headerSize < (version >= 3 ? 80u : version >= 2 ? 65u : 64u) || headerSize > bytes.size() ||
        !width || !height || !mipCount || mipCount > std::bit_width(unsigned(std::max(width, height))) ||
        !frames || (version >= 2 && u16(63) != 1))
        ThrowAssetError(path, "invalid header or unsupported volume texture");

    std::int64_t offset = headerSize;
    if (version >= 3)
    {
        const auto count = u32(68);
        if (count > (headerSize - 80) / 8)
            ThrowAssetError(path, "truncated VTF resource directory");
        offset = 0;
        for (uint32_t i = 0; i < count; ++i)
            if (u32(80 + i * 8) == 0x30) // High-resolution image resource, with external data.
            {
                offset = u32(84 + i * 8);
                break;
            }
    }
    else if (data[61] && data[62])
        offset += VtfFormat(u32(57), path).size(data[61], data[62]);

    const auto format = VtfFormat(u32(52), path, srgb);
    std::int64_t end = offset;
    for (int mip = mipCount - 1; mip >= 0; --mip)
        end += std::int64_t(frames) * faces * format.size(std::max(1, width >> mip), std::max(1, height >> mip));
    if (offset < headerSize || end > std::int64_t(bytes.size()))
        ThrowAssetError(path, "VTF image data outside file bounds");
    if (frame < 0 || frame >= frames)
        ThrowAssetError(path, std::format("VTF frame {} out of range", frame));

    texture.initialize(width, height);
    const GlTexture::Binding binding(texture);
    const GLenum target = texture.target();
    GLint unpackAlignment = 4;
    hlmv_gl::glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpackAlignment);
    hlmv_gl::glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    // VTF order per mip, smallest first: frames, then faces in D3D order (+X -X +Y -Y +Z -Z), which GL shares.
    for (int mip = mipCount - 1; mip >= 0; --mip)
    {
        const int mipWidth = std::max(1, width >> mip), mipHeight = std::max(1, height >> mip);
        const auto length = format.size(mipWidth, mipHeight);
        offset += std::int64_t(frame) * faces * length; // frames come first within a mip
        for (int face = 0; face < faces; ++face, offset += length)
        {
            if (face == 6)
                continue; // pre-7.5 sphere map
            const GLenum glFace = cube ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
            if (format.compressed)
                hlmv_gl::glCompressedTexImage2D(glFace, mip, format.internal, mipWidth, mipHeight, 0, int(length), data + offset);
            else
                hlmv_gl::glTexImage2D(glFace, mip, GLint(format.internal), mipWidth, mipHeight, 0, format.source, GL_UNSIGNED_BYTE,
                                      data + offset);
        }
        offset += std::int64_t(frames - 1 - frame) * faces * length; // skip the remaining frames
    }
    hlmv_gl::glPixelStorei(GL_UNPACK_ALIGNMENT, unpackAlignment);
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_WRAP_S, flags & 4 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_WRAP_T, flags & 8 ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    const bool nearest = flags & 1;
    const GLint filter = nearest ? GL_NEAREST : GL_LINEAR;
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_MIN_FILTER, !nearest && mipCount > 1 && !(flags & 0x100) ? GL_LINEAR_MIPMAP_LINEAR : filter);
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_MAG_FILTER, filter);
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_BASE_LEVEL, 0);
    hlmv_gl::glTexParameteri(target, GL_TEXTURE_MAX_LEVEL, mipCount - 1);
    if (hlmv_gl::glGetError() != GL_NO_ERROR)
        ThrowAssetError(path, "OpenGL texture upload failed");
    return flags;
}

void UploadSolidColor(GlTexture &texture, RenderColor color, bool srgb)
{
    const uint8_t pixel[4] = {uint8_t(color.red()), uint8_t(color.green()), uint8_t(color.blue()), uint8_t(color.alpha())};
    texture.initialize(1, 1);
    const GlTexture::Binding binding(texture);
    hlmv_gl::glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    hlmv_gl::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

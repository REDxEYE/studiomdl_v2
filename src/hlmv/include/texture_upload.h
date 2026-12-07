#pragma once

// OpenGL texture uploads shared by the material system and shader ports.

#include <cstdint>
#include <string_view>

#include "gl/render_gl.h"
#include "render_math.h"

// The PC VTF 7.0-7.5 file `bytes` (read from `path`, named in errors), showing animation frame `frame`
// (0 .. VtfFrameCount-1): 2D, or a cube map (TEXTUREFLAGS_ENVMAP) when `texture` targets cube maps. Returns the VTF
// flags. Throws std::runtime_error with the path for unsupported formats or a mismatched target.
uint32_t UploadVtf(GlTexture &texture, std::string_view path, std::string_view bytes, bool srgb, int frame = 0);
// Animation frames in a VTF's header; 0 when it is not a VTF.
int VtfFrameCount(std::string_view bytes);
// ITexture::IsTranslucent: TEXTUREFLAGS_ONEBITALPHA or TEXTUREFLAGS_EIGHTBITALPHA.
constexpr bool VtfHasAlpha(uint32_t flags) { return flags & (0x1000 | 0x2000); }
// A 1x1 texture of `color`: Source's default and stand-in textures (white, black, flat normal, ...).
void UploadSolidColor(GlTexture &texture, RenderColor color, bool srgb = false);

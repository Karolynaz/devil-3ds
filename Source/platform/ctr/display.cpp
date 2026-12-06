#include "platform/ctr/display.hpp"
#include "platform/ctr/pixel_geometry.hpp"
#include "platform/ctr/ui_geometry.hpp"
#include "platform/ctr/world_view.hpp"
#include <SDL.h>
#include <3ds.h>
#include <citro3d.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace devilution {

namespace {
struct CTRPaletteEntry {
	uint8_t r, g, b;
	uint16_t rgb565;
	uint16_t dimRgb565;
	uint32_t rgba8;
};

CTRPaletteEntry bottomPalette[256];
uint16_t paletteRgb565[256];
uint16_t paletteDimRgb565[256];
uint32_t paletteRedBlue[256];
uint32_t paletteGreen[256];
bool paletteInitialized = false;

template <int Width>
constexpr std::array<uint16_t, Width> MakeNativeColumnLut()
{
	std::array<uint16_t, Width> cols {};
	for (int x = 0; x < Width; ++x)
		cols[x] = static_cast<uint16_t>(CtrNativeColumn(x, Width));
	return cols;
}

constexpr auto TopNativeCols = MakeNativeColumnLut<400>();
constexpr auto BottomNativeCols = MakeNativeColumnLut<320>();

inline uint16_t PackRgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}
} // namespace

#ifndef SDL_FITWIDTH
#define SDL_FITWIDTH 0x00400000
#endif
#ifndef SDL_FITHEIGHT
#define SDL_FITHEIGHT 0x00800000
#endif

uint32_t Get3DSScalingFlag(bool fitToScreen, int width, int height)
{
	return SDL_FITWIDTH | SDL_FITHEIGHT;
}

namespace {
bool nativePresenterSynchronized = false;
bool nativeDualScreenMode = false;
bool stereo3DDisabled = false;
bool screenFormatConfigured = false;
int bottomDirtyBuffers = 2;

// The world and native bottom HUD for the next present (one-shot).
bool worldFramePending = false;
CtrWorldFrame worldFrame {};
bool bottomFramePending = false;
bool lastBottomFrameValid = false;
CtrBottomFrame bottomFrame {};
CtrHudOverlay hudOverlay {};
CtrHudOverlay lastPresentedHudOverlay {};
bool lastHudHasWorld = false;
} // namespace

void CTR_UpdateBottomPalette(const SDL_Color *palette)
{
	if (palette == nullptr)
		return;

	for (int i = 0; i < 256; ++i) {
		const SDL_Color &c = palette[i];
		bottomPalette[i].r = c.r;
		bottomPalette[i].g = c.g;
		bottomPalette[i].b = c.b;

		const uint16_t rgb565 = PackRgb565(c.r, c.g, c.b);
		const uint16_t dim565 = PackRgb565(static_cast<uint8_t>(c.r >> CtrDimShift),
		    static_cast<uint8_t>(c.g >> CtrDimShift),
		    static_cast<uint8_t>(c.b >> CtrDimShift));
		bottomPalette[i].rgb565 = rgb565;
		bottomPalette[i].dimRgb565 = dim565;
		paletteRgb565[i] = rgb565;
		paletteDimRgb565[i] = dim565;

		bottomPalette[i].rgba8 = (static_cast<uint32_t>(c.r) << 24) | (static_cast<uint32_t>(c.g) << 16)
		    | (static_cast<uint32_t>(c.b) << 8) | 0xFF;
		paletteRedBlue[i] = static_cast<uint32_t>(c.r) | (static_cast<uint32_t>(c.b) << 16);
		paletteGreen[i] = c.g;
	}
	paletteInitialized = true;
	bottomDirtyBuffers = 2;
}

void CTR_BlitBottomScreen(const uint8_t *srcPixels, int srcPitch, int srcX, int srcY, int width, int height)
{
	if (srcPixels == nullptr || !paletteInitialized)
		return;

	u16 fbW = 0, fbH = 0;
	u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fbW, &fbH);
	if (fb == nullptr)
		return;

	const GSPGPU_FramebufferFormat format = gfxGetScreenFormat(GFX_BOTTOM);
	const int blitW = std::min(width, 320);
	const int blitH = std::min(height, 240);

	if (format == GSP_RGB565_OES) {
		u16 *fb16 = reinterpret_cast<u16 *>(fb);
		for (int y = 0; y < blitH; ++y) {
			const uint8_t *srcRow = srcPixels + (srcY + y) * srcPitch + srcX;
			const int hw_x = 239 - y;
			for (int x = 0; x < blitW; ++x) {
				fb16[x * 240 + hw_x] = paletteRgb565[srcRow[x]];
			}
		}
	} else if (format == GSP_BGR8_OES) {
		for (int y = 0; y < blitH; ++y) {
			const uint8_t *srcRow = srcPixels + (srcY + y) * srcPitch + srcX;
			const int hw_x = 239 - y;
			for (int x = 0; x < blitW; ++x) {
				const size_t offset = (static_cast<size_t>(x) * 240 + hw_x) * 3;
				const CTRPaletteEntry &entry = bottomPalette[srcRow[x]];
				fb[offset + 0] = entry.b;
				fb[offset + 1] = entry.g;
				fb[offset + 2] = entry.r;
			}
		}
	} else {
		u32 *fb32 = reinterpret_cast<u32 *>(fb);
		for (int y = 0; y < blitH; ++y) {
			const uint8_t *srcRow = srcPixels + (srcY + y) * srcPitch + srcX;
			const int hw_x = 239 - y;
			for (int x = 0; x < blitW; ++x) {
				fb32[x * 240 + hw_x] = bottomPalette[srcRow[x]].rgba8;
			}
		}
	}
}

void CTR_PresentBottomScreen()
{
	gfxFlushBuffers();
}

void CTR_ClearBottomScreen()
{
	u16 fbW = 0, fbH = 0;
	u8 *fb = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, &fbW, &fbH);
	if (fb == nullptr)
		return;

	const GSPGPU_FramebufferFormat format = gfxGetScreenFormat(GFX_BOTTOM);
	const size_t bytesPerPixel = (format == GSP_RGB565_OES) ? 2 : ((format == GSP_BGR8_OES) ? 3 : 4);
	const size_t size = 320 * 240 * bytesPerPixel;
	memset(fb, 0, size);
	gfxFlushBuffers();
	bottomDirtyBuffers = 2;
}

namespace {

// Tiled 16x16 rotation keeps source cache lines hot in L1 across adjacent columns
// and writes 2 vertical pixels per 32-bit store in GSP_RGB565_OES.
template <int Width>
void BlitFramebufferRgb565Tiled(uint8_t *framebuffer, const uint8_t *source, int pitch, const uint16_t *cols)
{
	uint16_t tile[16][16];
	auto *fb32 = reinterpret_cast<uint32_t *>(framebuffer);
	for (int x0 = 0; x0 < Width; x0 += 16) {
		const int tileW = std::min(16, Width - x0);
		for (int y0 = 0; y0 < 240; y0 += 16) {
			const int yEnd = y0 + 16;
			for (int ty = 0; ty < 16; ++ty) {
				const uint8_t *row = source + (239 - (y0 + ty)) * pitch;
				for (int tx = 0; tx < tileW; ++tx)
					tile[tx][ty] = paletteRgb565[row[cols[x0 + tx]]];
			}
			for (int tx = 0; tx < tileW; ++tx) {
				uint32_t *dst32 = fb32 + (x0 + tx) * 120 + (y0 >> 1);
				const uint16_t *colTile = tile[tx];
				for (int ty = 0; ty < 16; ty += 2) {
					*dst32++ = static_cast<uint32_t>(colTile[ty]) | (static_cast<uint32_t>(colTile[ty + 1]) << 16);
				}
			}
			(void)yEnd;
		}
	}
}

void BlitNativeBottomRgb565Tiled(uint8_t *framebuffer, const uint8_t *source, int pitch)
{
	uint16_t tile[16][16];
	auto *fb32 = reinterpret_cast<uint32_t *>(framebuffer);
	for (int x0 = 0; x0 < 320; x0 += 16) {
		for (int y0 = 0; y0 < 240; y0 += 16) {
			for (int ty = 0; ty < 16; ++ty) {
				const uint8_t *row = source + (239 - (y0 + ty)) * pitch + x0;
				for (int tx = 0; tx < 16; ++tx)
					tile[tx][ty] = paletteRgb565[row[tx]];
			}
			for (int tx = 0; tx < 16; ++tx) {
				uint32_t *dst32 = fb32 + (x0 + tx) * 120 + (y0 >> 1);
				const uint16_t *colTile = tile[tx];
				for (int ty = 0; ty < 16; ty += 2) {
					*dst32++ = static_cast<uint32_t>(colTile[ty]) | (static_cast<uint32_t>(colTile[ty + 1]) << 16);
				}
			}
		}
	}
}

void BlitTopWithWorldRgb565Tiled(uint8_t *framebuffer, const uint8_t *source, int pitch, const uint8_t *world, int worldPitch)
{
	uint16_t tile[16][16];
	auto *fb32 = reinterpret_cast<uint32_t *>(framebuffer);
	for (int x0 = 0; x0 < CtrScreenWidth; x0 += 16) {
		for (int y0 = 0; y0 < CtrScreenHeight; y0 += 16) {
			for (int ty = 0; ty < 16; ++ty) {
				const int srcY = 239 - (y0 + ty);
				const uint8_t *uiRow = source + srcY * pitch;
				const uint8_t *worldRow = world + srcY * worldPitch + x0;
				for (int tx = 0; tx < 16; ++tx) {
					const uint8_t ui = uiRow[TopNativeCols[x0 + tx]];
					if (ui == CtrWorldKeyIndex) {
						tile[tx][ty] = paletteRgb565[worldRow[tx]];
					} else if (ui == CtrWorldDimKeyIndex) {
						tile[tx][ty] = paletteDimRgb565[worldRow[tx]];
					} else {
						tile[tx][ty] = paletteRgb565[ui];
					}
				}
			}
			for (int tx = 0; tx < 16; ++tx) {
				uint32_t *dst32 = fb32 + (x0 + tx) * 120 + (y0 >> 1);
				const uint16_t *colTile = tile[tx];
				for (int ty = 0; ty < 16; ty += 2) {
					*dst32++ = static_cast<uint32_t>(colTile[ty]) | (static_cast<uint32_t>(colTile[ty + 1]) << 16);
				}
			}
		}
	}
}

template <int Width, GSPGPU_FramebufferFormat Format>
void BlitFramebuffer(uint8_t *framebuffer, const uint8_t *source, int pitch)
{
	if constexpr (Format == GSP_RGB565_OES) {
		const uint16_t *cols = Width == 400 ? TopNativeCols.data() : BottomNativeCols.data();
		BlitFramebufferRgb565Tiled<Width>(framebuffer, source, pitch, cols);
		return;
	}
	constexpr int BytesPerPixel = Format == GSP_BGR8_OES ? 3 : 4;
	const uint16_t *cols = Width == 400 ? TopNativeCols.data() : BottomNativeCols.data();
	for (int x = 0; x < Width; ++x) {
		const uint8_t *src = source + cols[x] + 239 * pitch;
		uint8_t *dst = framebuffer + x * 240 * BytesPerPixel;
		for (int y = 0; y < 239; ++y, dst += BytesPerPixel, src -= pitch) {
			const CTRPaletteEntry &color = bottomPalette[*src];
			if constexpr (Format == GSP_BGR8_OES) {
				dst[0] = color.b;
				dst[1] = color.g;
				dst[2] = color.r;
			} else {
				*reinterpret_cast<uint32_t *>(dst) = color.rgba8;
			}
		}
		const CTRPaletteEntry &color = bottomPalette[*src];
		if constexpr (Format == GSP_BGR8_OES) {
			dst[0] = color.b;
			dst[1] = color.g;
			dst[2] = color.r;
		} else {
			*reinterpret_cast<uint32_t *>(dst) = color.rgba8;
		}
	}
}

template <int Width>
void BlitFramebuffer(uint8_t *framebuffer, GSPGPU_FramebufferFormat format, const uint8_t *source, int pitch)
{
	switch (format) {
	case GSP_RGB565_OES: BlitFramebuffer<Width, GSP_RGB565_OES>(framebuffer, source, pitch); break;
	case GSP_BGR8_OES: BlitFramebuffer<Width, GSP_BGR8_OES>(framebuffer, source, pitch); break;
	case GSP_RGBA8_OES: BlitFramebuffer<Width, GSP_RGBA8_OES>(framebuffer, source, pitch); break;
	default: break;
	}
}

template <GSPGPU_FramebufferFormat Format>
inline void StoreColor(uint8_t *dst, uint32_t r, uint32_t g, uint32_t b)
{
	if constexpr (Format == GSP_RGB565_OES) {
		*reinterpret_cast<uint16_t *>(dst) = static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
	} else if constexpr (Format == GSP_BGR8_OES) {
		dst[0] = static_cast<uint8_t>(b);
		dst[1] = static_cast<uint8_t>(g);
		dst[2] = static_cast<uint8_t>(r);
	} else {
		*reinterpret_cast<uint32_t *>(dst) = (r << 24) | (g << 16) | (b << 8) | 0xFF;
	}
}

template <GSPGPU_FramebufferFormat Format>
inline void StorePaletteColor(uint8_t *dst, uint8_t index)
{
	if constexpr (Format == GSP_RGB565_OES) {
		*reinterpret_cast<uint16_t *>(dst) = paletteRgb565[index];
	} else if constexpr (Format == GSP_BGR8_OES) {
		const CTRPaletteEntry &color = bottomPalette[index];
		dst[0] = color.b;
		dst[1] = color.g;
		dst[2] = color.r;
	} else {
		*reinterpret_cast<uint32_t *>(dst) = bottomPalette[index].rgba8;
	}
}

// Column-major HUD overlay with fast paths for opaque pixels (e.g., XP bar).
template <GSPGPU_FramebufferFormat Format>
void BlitHudOverlay(uint8_t *framebuffer, const CtrHudOverlay &overlay)
{
	constexpr int BytesPerPixel = Format == GSP_BGR8_OES ? 3 : Format == GSP_RGB565_OES ? 2 : 4;
	const auto pixel = [&](int x, int y) { return framebuffer + (x * 240 + (239 - y)) * BytesPerPixel; };
	const auto blend = [&](uint8_t *dst, const uint8_t *rgba) {
		const uint32_t alpha = overlay.opacity == 255 ? rgba[3] : (rgba[3] * overlay.opacity / 255);
		if (alpha == 0) return;
		if (alpha == 255) {
			StoreColor<Format>(dst, rgba[0], rgba[1], rgba[2]);
			return;
		}
		uint32_t r, g, b;
		if constexpr (Format == GSP_RGB565_OES) {
			const auto color = *reinterpret_cast<uint16_t *>(dst);
			r = ((color >> 11) & 31) * 255 / 31;
			g = ((color >> 5) & 63) * 255 / 63;
			b = (color & 31) * 255 / 31;
		} else if constexpr (Format == GSP_BGR8_OES) {
			r = dst[2]; g = dst[1]; b = dst[0];
		} else {
			const auto color = *reinterpret_cast<uint32_t *>(dst);
			r = color >> 24; g = (color >> 16) & 255; b = (color >> 8) & 255;
		}
		const uint32_t a256 = alpha + (alpha >> 7);
		const uint32_t inv = 256 - a256;
		StoreColor<Format>(dst,
		    (rgba[0] * a256 + r * inv) >> 8,
		    (rgba[1] * a256 + g * inv) >> 8,
		    (rgba[2] * a256 + b * inv) >> 8);
	};
	const uint8_t experience[] = { 0xC1, 0x7A, 0x00, 255 };
	const int xpWidth = std::clamp(overlay.experiencePixels, 0, CtrBottomExperienceBar.size.width);
	const int xpStartY = CtrBottomExperienceBar.position.y;
	const int xpEndY = xpStartY + CtrBottomExperienceBar.size.height;
	for (int x = 0; x < xpWidth; ++x) {
		uint8_t *dst = pixel(CtrBottomExperienceBar.position.x + x, xpEndY - 1);
		for (int y = xpEndY - 1; y >= xpStartY; --y, dst += BytesPerPixel)
			blend(dst, experience);
	}
	for (int slot = 0; slot < 4; ++slot) {
		if (overlay.badges[slot] == nullptr) continue;
		const Point pos = CtrHudBadgePositions[slot];
		for (int x = 0; x < CtrHudBadgeSize; ++x) {
			uint8_t *dst = pixel(pos.x + x, pos.y + CtrHudBadgeSize - 1);
			for (int y = CtrHudBadgeSize - 1; y >= 0; --y, dst += BytesPerPixel) {
				blend(dst, overlay.badges[slot] + (y * CtrHudBadgeSize + x) * 4);
			}
		}
	}
}

template <GSPGPU_FramebufferFormat Format>
void BlitTopWithWorld(uint8_t *framebuffer, const uint8_t *source, int pitch, const uint8_t *world, int worldPitch)
{
	if constexpr (Format == GSP_RGB565_OES) {
		BlitTopWithWorldRgb565Tiled(framebuffer, source, pitch, world, worldPitch);
		return;
	}
	constexpr int BytesPerPixel = Format == GSP_BGR8_OES ? 3 : 4;
	for (int x = 0; x < CtrScreenWidth; ++x) {
		const int column = TopNativeCols[x];
		const uint8_t *ui = source + column + (CtrScreenHeight - 1) * pitch;
		const uint8_t *scene = world + x + (CtrScreenHeight - 1) * worldPitch;
		uint8_t *dst = framebuffer + x * CtrScreenHeight * BytesPerPixel;
		for (int y = 0; y < CtrScreenHeight; ++y, dst += BytesPerPixel) {
			if (*ui == CtrWorldKeyIndex) {
				StorePaletteColor<Format>(dst, *scene);
			} else if (*ui == CtrWorldDimKeyIndex) {
				const uint32_t redBlue = CtrDimRedBlue(paletteRedBlue[*scene]);
				StoreColor<Format>(dst, redBlue & 0xFF, CtrDimChannel(paletteGreen[*scene]), redBlue >> 16);
			} else {
				StorePaletteColor<Format>(dst, *ui);
			}
			if (y != CtrScreenHeight - 1) { ui -= pitch; scene -= worldPitch; }
		}
	}
}

void BlitTopWithWorld(uint8_t *fb, GSPGPU_FramebufferFormat format, const uint8_t *ui, int pitch, const uint8_t *world, int worldPitch)
{
	switch (format) {
	case GSP_RGB565_OES: BlitTopWithWorld<GSP_RGB565_OES>(fb, ui, pitch, world, worldPitch); break;
	case GSP_BGR8_OES: BlitTopWithWorld<GSP_BGR8_OES>(fb, ui, pitch, world, worldPitch); break;
	case GSP_RGBA8_OES: BlitTopWithWorld<GSP_RGBA8_OES>(fb, ui, pitch, world, worldPitch); break;
	default: break;
	}
}

bool HudOverlayDiffers(const CtrHudOverlay &a, const CtrHudOverlay &b)
{
	if (a.visible != b.visible || a.experiencePixels != b.experiencePixels || a.opacity != b.opacity)
		return true;
	for (int i = 0; i < 4; ++i) {
		if (a.badges[i] != b.badges[i])
			return true;
	}
	return false;
}

} // namespace

void CTR_SetWorldFrame(const CtrWorldFrame &frame)
{
	if (frame.pixels == nullptr) {
		worldFramePending = false;
		bottomFramePending = false;
		lastBottomFrameValid = false;
		return;
	}
	if (frame.pitch < CtrWorldWidth())
		return;
	worldFrame = frame;
	worldFramePending = true;
}

void CTR_SetBottomFrame(const CtrBottomFrame &frame)
{
	if (frame.pixels == nullptr || frame.pitch < 320) {
		bottomFramePending = false;
		lastBottomFrameValid = false;
		return;
	}
	bottomFrame = frame;
	bottomFramePending = true;
	lastBottomFrameValid = true;
}

void CTR_RepeatBottomFrame()
{
	if (lastBottomFrameValid) {
		bottomFrame.dirty = false;
		bottomFramePending = true;
	}
}

void CTR_ConfigureFramePresenter(bool dualScreen)
{
	// SDL_SetVideoMode has joined the old renderer thread and deleted its
	// targets. The new worker is idle until SDL_Flip signals it.
	nativeDualScreenMode = dualScreen;
	nativePresenterSynchronized = false;
	stereo3DDisabled = false;
	screenFormatConfigured = false;
	bottomDirtyBuffers = 2;
	gfxSet3D(false);
	stereo3DDisabled = true;
	// Synchronize on the first present when GPU access is available. A failed
	// initial attempt must never hand the keyed UI canvas to SDL's GPU renderer.
	worldFramePending = false;
	bottomFramePending = false;
	lastBottomFrameValid = false;
}

void CTR_SetHudOverlay(const CtrHudOverlay &overlay)
{
	if (HudOverlayDiffers(hudOverlay, overlay))
		bottomDirtyBuffers = 2;
	hudOverlay = overlay;
}

void CTR_InvalidateFramePresenter()
{
	nativePresenterSynchronized = false;
	stereo3DDisabled = false;
	screenFormatConfigured = false;
	bottomDirtyBuffers = 2;
	worldFramePending = false;
	bottomFramePending = false;
	lastBottomFrameValid = false;
	worldFrame = {};
	bottomFrame = {};
}

bool CTR_PresentFrame(const SDL_Surface *surface)
{
	// The world and bottom frame are for this present only.
	const bool hasWorld = worldFramePending;
	worldFramePending = false;
	const bool hasBottom = bottomFramePending;
	bottomFramePending = false;

	if (!gspHasGpuRight())
		return true;
	// Initial palette setup can precede the first UI frame. Keep SDL
	// inactive until it is ready, rather than waking its GPU worker.
	if (nativeDualScreenMode && !paletteInitialized)
		return true;
	if (!nativeDualScreenMode || surface == nullptr || surface->pixels == nullptr || surface->format == nullptr
	    || surface->format->BitsPerPixel != 8 || surface->w != 640 || surface->h != 480
	    || surface->pitch < surface->w || !paletteInitialized) {
		// Citro3D's regular SDL path presents a flat frame in this case.
		if (screenFormatConfigured) {
			gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);
			gfxSetScreenFormat(GFX_BOTTOM, GSP_BGR8_OES);
			screenFormatConfigured = false;
		}
		gfxSet3D(false);
		stereo3DDisabled = false;
		nativePresenterSynchronized = false;
		return false;
	}
	if (!nativePresenterSynchronized) {
		if (!C3D_FrameBegin(C3D_FRAME_NONBLOCK))
			return true; // Keep SDL idle and retry when GPU access is restored.
		C3D_FrameEnd(GX_CMDLIST_FLUSH);
		nativePresenterSynchronized = true;
	}
	if (!stereo3DDisabled) {
		gfxSet3D(false);
		stereo3DDisabled = true;
	}
	if (!screenFormatConfigured) {
		if (gfxGetScreenFormat(GFX_TOP) != GSP_RGB565_OES)
			gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
		if (gfxGetScreenFormat(GFX_BOTTOM) != GSP_RGB565_OES)
			gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
		screenFormatConfigured = true;
		bottomDirtyBuffers = 2;
	}

	u16 fbW = 0, fbH = 0;
	u8 *fbLeft = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, &fbW, &fbH);
	if (fbLeft == nullptr)
		return false;

	const GSPGPU_FramebufferFormat topFormat = gfxGetScreenFormat(GFX_TOP);
	const GSPGPU_FramebufferFormat bottomFormat = gfxGetScreenFormat(GFX_BOTTOM);
	if ((topFormat != GSP_BGR8_OES && topFormat != GSP_RGB565_OES && topFormat != GSP_RGBA8_OES)
	    || (bottomFormat != GSP_BGR8_OES && bottomFormat != GSP_RGB565_OES && bottomFormat != GSP_RGBA8_OES))
		return false;

	const uint8_t *srcPixels = static_cast<const uint8_t *>(surface->pixels);
	const int srcPitch = surface->pitch;
	if (hasWorld) {
		BlitTopWithWorld(fbLeft, topFormat, srcPixels, srcPitch, worldFrame.pixels, worldFrame.pitch);
	} else {
		BlitFramebuffer<400>(fbLeft, topFormat, srcPixels, srcPitch);
	}
	const size_t topBpp = topFormat == GSP_RGB565_OES ? 2 : (topFormat == GSP_BGR8_OES ? 3 : 4);
	GSPGPU_FlushDataCache(fbLeft, static_cast<u32>(CtrScreenWidth * CtrScreenHeight * topBpp));

	if (!hasBottom || bottomFrame.dirty || hasWorld != lastHudHasWorld || HudOverlayDiffers(hudOverlay, lastPresentedHudOverlay)) {
		bottomDirtyBuffers = 2;
		lastHudHasWorld = hasWorld;
		lastPresentedHudOverlay = hudOverlay;
	}

	const bool updateBottom = bottomDirtyBuffers > 0;
	if (updateBottom) {
		u8 *fbBottom = gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, nullptr, nullptr);
		if (fbBottom == nullptr)
			return false;
		if (hasBottom && bottomFormat == GSP_RGB565_OES) {
			BlitNativeBottomRgb565Tiled(fbBottom, bottomFrame.pixels, bottomFrame.pitch);
		} else if (hasBottom) {
			CTR_BlitBottomScreen(bottomFrame.pixels, bottomFrame.pitch, 0, 0, 320, 240);
		} else {
			BlitFramebuffer<320>(fbBottom, bottomFormat, srcPixels + 240 * srcPitch, srcPitch);
		}
		if (hasWorld && hudOverlay.visible) {
			switch (bottomFormat) {
			case GSP_RGB565_OES: BlitHudOverlay<GSP_RGB565_OES>(fbBottom, hudOverlay); break;
			case GSP_BGR8_OES: BlitHudOverlay<GSP_BGR8_OES>(fbBottom, hudOverlay); break;
			case GSP_RGBA8_OES: BlitHudOverlay<GSP_RGBA8_OES>(fbBottom, hudOverlay); break;
			default: break;
			}
		}
		const size_t botBpp = bottomFormat == GSP_RGB565_OES ? 2 : (bottomFormat == GSP_BGR8_OES ? 3 : 4);
		GSPGPU_FlushDataCache(fbBottom, static_cast<u32>(320 * 240 * botBpp));
		--bottomDirtyBuffers;
	}

	gspWaitForVBlank();
	gfxScreenSwapBuffers(GFX_TOP, false);
	if (updateBottom)
		gfxScreenSwapBuffers(GFX_BOTTOM, false);
	return true;
}

} // namespace devilution

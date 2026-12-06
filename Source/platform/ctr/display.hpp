#pragma once

#include <cstdint>
#include <SDL.h>

namespace devilution {

uint32_t Get3DSScalingFlag(bool fitToScreen, int width, int height);

void CTR_UpdateBottomPalette(const SDL_Color *palette);
void CTR_BlitBottomScreen(const uint8_t *srcPixels, int srcPitch, int srcX, int srcY, int width, int height);
void CTR_PresentBottomScreen();
void CTR_ClearBottomScreen();

/**
 * @brief The world buffer for one present of the top screen.
 *
 * The top screen shows the world in each pixel where the UI layer (the main
 * surface) has the key index CtrWorldKeyIndex (world_view.hpp).
 */
struct CtrWorldFrame {
	/** @brief First pixel of the 8-bit world buffer. */
	const uint8_t *pixels;
	int pitch;
	const uint8_t *rightPixels;
	int rightPitch;
};

/** @brief Sets the world for the next present only. A null pixels pointer cancels any pending scene. */
void CTR_SetWorldFrame(const CtrWorldFrame &frame);

/** @brief Optional native 320x240 bottom HUD buffer for one present, bypassing 640-wide scaling. */
struct CtrBottomFrame {
	const uint8_t *pixels = nullptr;
	int pitch = 0;
	bool dirty = true;
};
void CTR_SetBottomFrame(const CtrBottomFrame &frame);
void CTR_RepeatBottomFrame();

struct CtrHudOverlay {
	const uint8_t *badges[4] {};
	int experiencePixels = 0;
	bool visible = false;
	uint8_t opacity = 255;
};
// Native RGBA decorations preserve the Figma color/alpha beyond the game palette.
void CTR_SetHudOverlay(const CtrHudOverlay &overlay);
void CTR_ConfigureFramePresenter(bool dualScreen);
bool CTR_PresentFrame(const SDL_Surface *surface);
void CTR_InvalidateFramePresenter();

} // namespace devilution

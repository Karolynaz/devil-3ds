#include "platform/ctr/world_surface.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include "platform/ctr/display.hpp"

namespace devilution {
namespace {
std::optional<OwnedSurface> WorldBuffer;
bool WorldFrameValid = false;
const uint8_t *CustomWorldPixels = nullptr;
int CustomWorldPitch = 0;
uintptr_t UiCanvasBegin = 0;
uintptr_t UiCanvasTopEnd = 0;

void GiveWorldToPresenter()
{
	if (CustomWorldPixels != nullptr)
		CTR_SetWorldFrame({ CustomWorldPixels, CustomWorldPitch, nullptr, 0 });
	else if (WorldBuffer)
		CTR_SetWorldFrame({ WorldBuffer->at(0, 0), WorldBuffer->pitch(), nullptr, 0 });
}
} // namespace
const Surface &CtrWorldSurface()
{
	if (!WorldBuffer)
		WorldBuffer.emplace(CtrWorldWidth(), CtrWorldHeight());
	return *WorldBuffer;
}
void CtrWorldClearUiKeys(const Surface &out)
{
	const int h = std::min(out.h(), CtrScreenHeight);
	UiCanvasBegin = reinterpret_cast<uintptr_t>(out.begin());
	UiCanvasTopEnd = reinterpret_cast<uintptr_t>(out.at(0, h));
	if (out.pitch() == out.w()) {
		std::memset(out.at(0, 0), CtrWorldKeyIndex, static_cast<size_t>(out.w()) * h);
	} else {
		for (int y = 0; y < h; ++y)
			std::memset(out.at(0, y), CtrWorldKeyIndex, static_cast<size_t>(out.w()));
	}
}
void CtrWorldBeginFrame(const Surface &out)
{
	CustomWorldPixels = nullptr;
	CustomWorldPitch = 0;
	const Surface &world = CtrWorldSurface();
	// Transparent town tiles do not cover every pixel. Never let uncovered
	// pixels retain scenery from a previous camera position.
	if (world.pitch() == world.w()) {
		std::memset(world.at(0, 0), 0, static_cast<size_t>(world.w()) * world.h());
	} else {
		for (int y = 0; y < world.h(); ++y)
			std::memset(world.at(0, y), 0, static_cast<size_t>(world.w()));
	}
	CtrWorldClearUiKeys(out);
	WorldFrameValid = true;
	GiveWorldToPresenter();
}
void CtrWorldSetCustomFrame(const uint8_t *pixels, int pitch)
{
	CustomWorldPixels = pixels;
	CustomWorldPitch = pitch;
	WorldFrameValid = (pixels != nullptr);
	if (WorldFrameValid)
		GiveWorldToPresenter();
}
void CtrWorldRepeatFrame()
{
	if (WorldFrameValid) {
		GiveWorldToPresenter();
		CTR_RepeatBottomFrame();
	}
}
void CtrWorldClearFrame()
{
	WorldFrameValid = false;
	CustomWorldPixels = nullptr;
	CustomWorldPitch = 0;
	CTR_SetWorldFrame({ nullptr, 0, nullptr, 0 });
}
bool CtrIsUiLayer(const Surface &out)
{
	if (!WorldFrameValid || UiCanvasBegin == 0)
		return false;
	const uintptr_t addr = reinterpret_cast<uintptr_t>(out.begin());
	return addr >= UiCanvasBegin && addr < UiCanvasTopEnd;
}
int CtrStereoSpriteOffset() { return 0; }
} // namespace devilution

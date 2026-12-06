#include "DiabloUI/diabloui.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#ifdef USE_SDL3
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_surface.h>
#include <SDL3/SDL_timer.h>
#else
#include <SDL.h>
#endif

#include <function_ref.hpp>

#include "DiabloUI/button.h"
#include "DiabloUI/scrollbar.h"
#include "DiabloUI/text_input.hpp"
#include "DiabloUI/ui_flags.hpp"
#include "DiabloUI/ui_item.h"
#include "appfat.h"
#include "controls/control_mode.hpp"
#include "controls/controller.h"
#include "controls/input.h"
#include "controls/menu_controls.h"
#include "diablo.h"
#include "discord/discord.h"
#include "effects.h"
#include "engine/clx_sprite.hpp"
#include "engine/dx.h"
#include "engine/load_pcx.hpp"
#include "engine/palette.h"
#include "engine/render/clx_render.hpp"
#include "engine/render/text_render.hpp"
#include "engine/sound.h"
#include "engine/surface.hpp"
#include "engine/ticks.hpp"
#include "headless_mode.hpp"
#include "game_mode.hpp"
#include "hwcursor.hpp"
#include "init.hpp"
#include "options.h"
#include "player.h"
#include "sound_effect_enums.h"
#include "tables/playerdat.hpp"
#include "utils/algorithm/container.hpp"
#include "utils/display.h"
#include "utils/enum_traits.h"
#include "utils/is_of.hpp"
#include "utils/screen_reader.hpp"
#include "utils/sdl_compat.h"
#include "utils/sdl_geometry.h"
#include "utils/str_cat.hpp"
#include "utils/ui_fwd.h"
#include "utils/utf8.hpp"

#ifdef __SWITCH__
// for virtual keyboard on Switch
#include "platform/switch/keyboard.h"
#endif
#ifdef __vita__
// for virtual keyboard on Vita
#include "platform/vita/keyboard.h"
#endif
#ifdef __3DS__
// for virtual keyboard on 3DS
#include "platform/ctr/keyboard.h"
#include "platform/ctr/pixel_geometry.hpp"
#include "platform/ctr/world_surface.hpp"
#endif

namespace devilution {

OptionalOwnedClxSpriteList ArtLogo;
OptionalOwnedClxSpriteList DifficultyIndicator;

std::array<OptionalOwnedClxSpriteList, 3> ArtFocus;

OptionalOwnedClxSpriteList ArtBackgroundWidescreen;
OptionalOwnedClxSpriteList ArtBackground;
OptionalOwnedClxSpriteList ArtCursor;

std::size_t SelectedItem = 0;

#ifdef __3DS__
bool gb3DSUseBottomBoxBackground = false;
bool gb3DSBackgroundIsTitle = false;
#endif

namespace {

OptionalOwnedClxSpriteList ArtHero;
std::vector<uint8_t> ArtHeroPortraitOrder;
std::vector<OptionalOwnedClxSpriteList> ArtHeroOverrides;

std::size_t SelectedItemMax;
std::size_t ListViewportSize = 1;
std::size_t listOffset = 0;

void (*gfnListFocus)(size_t value);
void (*gfnListSelect)(size_t value);
void (*gfnListEsc)();
void (*gfnFullscreen)();
bool (*gfnListYesNo)();
std::vector<UiItemBase *> gUiItems;
UiList *gUiList = nullptr;
bool UiItemsWraps;

std::optional<TextInputState> UiTextInputState;
bool allowEmptyTextInput = false;

constexpr Uint32 ListDoubleClickTimeMs = 500;
std::size_t lastListClickIndex = static_cast<std::size_t>(-1);
Uint32 lastListClickTicks = 0;

struct ScrollBarState {
	bool upArrowPressed;
	bool downArrowPressed;

	ScrollBarState()
	{
		upArrowPressed = false;
		downArrowPressed = false;
	}
} scrollBarState;

void AdjustListOffset(std::size_t itemIndex)
{
	if (itemIndex >= listOffset + ListViewportSize)
		listOffset = itemIndex - (ListViewportSize - 1);
	if (itemIndex < listOffset)
		listOffset = itemIndex;
}

uint32_t fadeTc;
int fadeValue;

void StartUiFadeIn()
{
	fadeValue = 0;
	fadeTc = 0;
}

void UiUpdateFadePalette()
{
	if (fadeValue == 256) return;
	if (fadeValue == 0 && fadeTc == 0) {
		// Start the fade-in.
		fadeTc = SDL_GetTicks();
		fadeValue = 0;
		BlackPalette();
		// We can skip hardware cursor update for fade level 0 (everything is black).
		return;
	}

	const int prevFadeValue = fadeValue;
	fadeValue = static_cast<int>((SDL_GetTicks() - fadeTc) / 2.083); // 32 frames @ 60hz
	if (fadeValue == prevFadeValue) return;

	if (fadeValue >= 256) {
		// Finish the fade-in:
		fadeValue = 256;
		fadeTc = 0;
		ApplyGlobalBrightness(system_palette.data(), logical_palette.data());
		SystemPaletteUpdated();
		if (IsHardwareCursor()) ReinitializeHardwareCursor();
		return;
	}

	SDL_Color palette[256];
	ApplyGlobalBrightness(palette, logical_palette.data());
	ApplyFadeLevel(fadeValue, system_palette.data(), palette);

	SystemPaletteUpdated();
	if (IsHardwareCursor()) ReinitializeHardwareCursor();
}

#ifdef __3DS__
void HandleCtrTextInput(std::string_view textInput)
{
	if (!UiTextInputState) return;
	UiTextInputState->assign(textInput);
	UiFocusNavigationSelect();
}
#endif

} // namespace

bool IsTextInputActive()
{
	return UiTextInputState.has_value();
}

void UiInitList(void (*fnFocus)(size_t value), void (*fnSelect)(size_t value), void (*fnEsc)(), const std::vector<std::unique_ptr<UiItemBase>> &items, bool itemsWraps, void (*fnFullscreen)(), bool (*fnYesNo)(), size_t selectedItem /*= 0*/)
{
#ifdef __3DS__
	ctr_vkbdClear();
#endif
	SelectedItem = selectedItem;
	SelectedItemMax = 0;
	ListViewportSize = 1;
	gUiList = nullptr;
	gfnListFocus = fnFocus;
	gfnListSelect = fnSelect;
	gfnListEsc = fnEsc;
	gfnFullscreen = fnFullscreen;
	gfnListYesNo = fnYesNo;
	gUiItems.clear();
	for (const auto &item : items)
		gUiItems.push_back(item.get());
	UiItemsWraps = itemsWraps;
	listOffset = 0;
	if (fnFocus != nullptr)
		fnFocus(selectedItem);

#ifndef __SWITCH__
	SDLC_StopTextInput(ghMainWnd); // input is enabled by default
#endif
	UiScrollbar *uiScrollbar = nullptr;
	for (const auto &item : items) {
		if (item->IsType(UiType::Edit)) {
			auto *pItemUIEdit = static_cast<UiEdit *>(item.get());
			SDL_SetTextInputArea(ghMainWnd, &item->m_rect, 0);
			allowEmptyTextInput = pItemUIEdit->m_allowEmpty;
#ifdef __SWITCH__
			switch_start_text_input(pItemUIEdit->m_hint, pItemUIEdit->m_value, pItemUIEdit->m_max_length);
#elif defined(__vita__)
			vita_start_text_input(pItemUIEdit->m_hint, pItemUIEdit->m_value, pItemUIEdit->m_max_length);
#elif defined(__3DS__)
			ctr_vkbdInput(pItemUIEdit->m_hint, pItemUIEdit->m_value, &HandleCtrTextInput, &UiFocusNavigationEsc,
			    pItemUIEdit->m_max_length, pItemUIEdit->m_allowEmpty);
#else
			SDLC_StartTextInput(ghMainWnd);
#endif
			UiTextInputState.emplace(TextInputState::Options {
			    .value = pItemUIEdit->m_value,
			    .cursor = &pItemUIEdit->m_cursor,
			    .maxLength = pItemUIEdit->m_max_length,
			});
		} else if (item->IsType(UiType::List)) {
			auto *uiList = static_cast<UiList *>(item.get());
			SelectedItemMax = std::max(uiList->m_vecItems.size() - 1, static_cast<size_t>(0));
			ListViewportSize = uiList->viewportSize;
			gUiList = uiList;
			if (selectedItem <= SelectedItemMax && HasAnyOf(uiList->GetItem(selectedItem)->uiFlags, UiFlags::NeedsNextElement))
				AdjustListOffset(selectedItem + 1);
			SpeakText(uiList->GetItem(selectedItem)->m_text);
		} else if (item->IsType(UiType::Scrollbar)) {
			uiScrollbar = static_cast<UiScrollbar *>(item.get());
		}
	}

	AdjustListOffset(selectedItem);

	if (uiScrollbar != nullptr) {
#ifdef __3DS__
		// Controller navigation still scrolls the list without a visible scrollbar.
		uiScrollbar->Hide();
#else
		if (ListViewportSize >= static_cast<std::size_t>(SelectedItemMax + 1)) {
			uiScrollbar->Hide();
		} else {
			uiScrollbar->Show();
		}
#endif
	}
}

void UiRenderListItems()
{
	UiRenderItems(gUiItems);
}

void UiInitList_clear()
{
#ifdef __3DS__
	ctr_vkbdClear();
#endif
	SelectedItem = 0;
	SelectedItemMax = 0;
	ListViewportSize = 1;
	gfnListFocus = nullptr;
	gfnListSelect = nullptr;
	gfnListEsc = nullptr;
	gfnFullscreen = nullptr;
	gfnListYesNo = nullptr;
	gUiList = nullptr;
	gUiItems.clear();
	UiItemsWraps = false;
}

void UiPlayMoveSound()
{
	effects_play_sound(SfxID::MenuMove);
}

void UiPlaySelectSound()
{
	effects_play_sound(SfxID::MenuSelect);
}

namespace {

void UiFocus(std::size_t itemIndex, bool checkUp, bool ignoreItemsWraps = false)
{
	if (gUiList == nullptr) return;
	if (SelectedItem == itemIndex)
		return;

	AdjustListOffset(itemIndex);

	const auto *pItem = gUiList->GetItem(itemIndex);
	while (HasAnyOf(pItem->uiFlags, UiFlags::ElementHidden | UiFlags::ElementDisabled)) {
		if (checkUp) {
			if (itemIndex > 0)
				itemIndex -= 1;
			else if (UiItemsWraps && !ignoreItemsWraps)
				itemIndex = SelectedItemMax;
			else
				checkUp = false;
		} else {
			if (itemIndex < SelectedItemMax)
				itemIndex += 1;
			else if (UiItemsWraps && !ignoreItemsWraps)
				itemIndex = 0;
			else
				checkUp = true;
		}
		pItem = gUiList->GetItem(itemIndex);
	}
	SpeakText(pItem->m_text);

	if (HasAnyOf(pItem->uiFlags, UiFlags::NeedsNextElement))
		AdjustListOffset(itemIndex + 1);
	AdjustListOffset(itemIndex);

	SelectedItem = itemIndex;

	UiPlayMoveSound();

	if (gfnListFocus != nullptr)
		gfnListFocus(itemIndex);
}

void UiFocusUp()
{
	if (SelectedItem > 0)
		UiFocus(SelectedItem - 1, true);
	else if (UiItemsWraps)
		UiFocus(SelectedItemMax, true);
}

void UiFocusDown()
{
	if (SelectedItem < SelectedItemMax)
		UiFocus(SelectedItem + 1, false);
	else if (UiItemsWraps)
		UiFocus(0, false);
}

// UiFocusPageUp/Down mimics the slightly weird behaviour of actual Diablo.

void UiFocusPageUp()
{
	if (listOffset == 0) {
		UiFocus(0, true, true);
	} else {
		const std::size_t relpos = SelectedItem - listOffset;
		std::size_t prevPageStart = SelectedItem - relpos;
		if (prevPageStart >= ListViewportSize)
			prevPageStart -= ListViewportSize;
		else
			prevPageStart = 0;
		AdjustListOffset(prevPageStart);
		UiFocus(listOffset + relpos, true, true);
	}
}

void UiFocusPageDown()
{
	if (listOffset + ListViewportSize > SelectedItemMax) {
		UiFocus(SelectedItemMax, false, true);
	} else {
		const std::size_t relpos = SelectedItem - listOffset;
		std::size_t nextPageEnd = SelectedItem + (ListViewportSize - relpos - 1);
		if (nextPageEnd + ListViewportSize <= SelectedItemMax)
			nextPageEnd += ListViewportSize;
		else
			nextPageEnd = SelectedItemMax;
		AdjustListOffset(nextPageEnd);
		UiFocus(listOffset + relpos, false, true);
	}
}

bool HandleMenuAction(MenuAction menuAction)
{
	switch (menuAction) {
	case MenuAction_SELECT:
		UiFocusNavigationSelect();
		return true;
	case MenuAction_UP:
		UiFocusUp();
		return true;
	case MenuAction_DOWN:
		UiFocusDown();
		return true;
	case MenuAction_PAGE_UP:
		UiFocusPageUp();
		return true;
	case MenuAction_PAGE_DOWN:
		UiFocusPageDown();
		return true;
	case MenuAction_DELETE:
		UiFocusNavigationYesNo();
		return true;
	case MenuAction_BACK:
		if (gfnListEsc == nullptr)
			return false;
		UiFocusNavigationEsc();
		return true;
	default:
		return false;
	}
}

void UiOnBackgroundChange()
{
	StartUiFadeIn();

	if (IsHardwareCursorEnabled() && ArtCursor && ControlDevice == ControlTypes::KeyboardAndMouse && GetCurrentCursorInfo().type() != CursorType::UserInterface) {
		SetHardwareCursor(CursorInfo::UserInterfaceCursor());
	}

	// It may take some time to get to the first `UiFadeIn()` call from here
	// if there is non-trivial initialization work, such as loading the list
	// of single-player characters.
	//
	// Black out the screen immediately to make it appear more smooth.
	SDL_FillSurfaceRect(DiabloUiSurface(), nullptr, 0);
	if (DiabloUiSurface() == PalSurface)
		BltFast(nullptr, nullptr);
	RenderPresent();
}

void UiFocusNavigation(SDL_Event *event)
{
	switch (event->type) {
	case SDL_EVENT_KEY_UP:
	case SDL_EVENT_MOUSE_BUTTON_UP:
	case SDL_EVENT_MOUSE_MOTION:
	case SDL_EVENT_JOYSTICK_BUTTON_UP:
	case SDL_EVENT_JOYSTICK_AXIS_MOTION:
	case SDL_EVENT_JOYSTICK_BALL_MOTION:
	case SDL_EVENT_JOYSTICK_HAT_MOTION:
#ifndef USE_SDL1
	case SDL_EVENT_MOUSE_WHEEL:
	case SDL_EVENT_FINGER_UP:
	case SDL_EVENT_FINGER_MOTION:
	case SDL_EVENT_GAMEPAD_BUTTON_UP:
	case SDL_EVENT_GAMEPAD_AXIS_MOTION:
#endif
#ifdef USE_SDL3
	case SDL_EVENT_WINDOW_EXPOSED:
#else
#ifndef USE_SDL1
	case SDL_WINDOWEVENT:
#endif
	case SDL_SYSWMEVENT:
#endif
		mainmenu_restart_repintro();
		break;
	default:
		break;
	}

	bool menuActionHandled = false;
	for (const MenuAction menuAction : GetMenuActions(*event))
		menuActionHandled |= HandleMenuAction(menuAction);
	if (menuActionHandled)
		return;

#ifndef USE_SDL1
	if (event->type == SDL_EVENT_MOUSE_WHEEL) {
		if (SDLC_EventWheelIntY(*event) > 0) {
			UiFocusUp();
		} else if (SDLC_EventWheelIntY(*event) < 0) {
			UiFocusDown();
		}
		return;
	}
#else
	if (event->type == SDL_MOUSEBUTTONDOWN) {
		switch (event->button.button) {
		case SDL_BUTTON_WHEELUP:
			UiFocusUp();
			return;
		case SDL_BUTTON_WHEELDOWN:
			UiFocusDown();
			return;
		}
	}
#endif

	if (UiTextInputState.has_value() && HandleTextInputEvent(*event, *UiTextInputState)) {
		return;
	}

	if (IsAnyOf(event->type, SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP)
	    && UiItemMouseEvents(event, gUiItems)) {
		return;
	}
}

} // namespace

void UiHandleEvents(SDL_Event *event)
{
	if (event->type == SDL_EVENT_MOUSE_MOTION) {
		MousePosition = { SDLC_EventMotionIntX(*event), SDLC_EventMotionIntY(*event) };
		return;
	}

	if (event->type == SDL_EVENT_KEY_DOWN && SDLC_EventKey(*event) == SDLK_RETURN) {
		const auto *state = SDLC_GetKeyState();
		if (state[SDLC_KEYSTATE_LALT] != 0 || state[SDLC_KEYSTATE_RALT] != 0) {
			GetOptions().Graphics.fullscreen.SetValue(!IsFullScreen());
			SaveOptions();
			if (gfnFullscreen != nullptr)
				gfnFullscreen();
			return;
		}
	}

	if (event->type == SDL_EVENT_QUIT) {
		diablo_quit(0);
	}

#ifndef USE_SDL1
	HandleControllerAddedOrRemovedEvent(*event);

#ifdef USE_SDL3
	switch (event->type) {
	case SDL_EVENT_WINDOW_SHOWN:
	case SDL_EVENT_WINDOW_EXPOSED:
	case SDL_EVENT_WINDOW_RESTORED:
		gbActive = true;
		break;
	case SDL_EVENT_WINDOW_HIDDEN:
	case SDL_EVENT_WINDOW_MINIMIZED:
		gbActive = false;
		break;
	case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
		DoReinitializeHardwareCursor();
		break;
	case SDL_EVENT_WINDOW_FOCUS_LOST:
		if (*GetOptions().Gameplay.pauseOnFocusLoss) music_mute();
		break;
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
		if (*GetOptions().Gameplay.pauseOnFocusLoss) diablo_focus_unpause();
		break;
	default:
		break;
	}
#else
	if (event->type == SDL_WINDOWEVENT) {
		if (IsAnyOf(event->window.event, SDL_WINDOWEVENT_SHOWN, SDL_WINDOWEVENT_EXPOSED, SDL_WINDOWEVENT_RESTORED)) {
			gbActive = true;
		} else if (IsAnyOf(event->window.event, SDL_WINDOWEVENT_HIDDEN, SDL_WINDOWEVENT_MINIMIZED)) {
			gbActive = false;
		} else if (event->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
			// We reinitialize immediately (by calling `DoReinitializeHardwareCursor` instead of `ReinitializeHardwareCursor`)
			// because the cursor's Enabled state may have changed, resulting in changes to visibility.
			//
			// For example, if the previous size was too large for a hardware cursor then it was invisible
			// but may now become visible.
			DoReinitializeHardwareCursor();
		} else if (event->window.event == SDL_WINDOWEVENT_FOCUS_LOST && *GetOptions().Gameplay.pauseOnFocusLoss) {
			music_mute();
		} else if (event->window.event == SDL_WINDOWEVENT_FOCUS_GAINED && *GetOptions().Gameplay.pauseOnFocusLoss) {
			diablo_focus_unpause();
		}
	}
#endif
#else
	if (event->type == SDL_ACTIVEEVENT && (event->active.state & SDL_APPINPUTFOCUS) != 0) {
		if (event->active.gain == 0)
			music_mute();
		else
			diablo_focus_unpause();
	}
#endif
}

void UiFocusNavigationSelect()
{
	UiPlaySelectSound();
	if (UiTextInputState.has_value()) {
		if (!allowEmptyTextInput && UiTextInputState->empty()) {
			return;
		}
#ifndef __SWITCH__
		SDLC_StopTextInput(ghMainWnd);
#endif
		UiTextInputState = std::nullopt;
	}
	if (gfnListSelect != nullptr)
		gfnListSelect(SelectedItem);
}

void UiFocusNavigationEsc()
{
	UiPlaySelectSound();
	if (UiTextInputState.has_value()) {
#ifndef __SWITCH__
		SDLC_StopTextInput(ghMainWnd);
#endif
		UiTextInputState = std::nullopt;
	}
	if (gfnListEsc != nullptr)
		gfnListEsc();
}

void UiFocusNavigationYesNo()
{
	if (gfnListYesNo == nullptr)
		return;

	if (gfnListYesNo())
		UiPlaySelectSound();
}

namespace {

bool IsInsideRect(const SDL_Event &event, const SDL_Rect &rect)
{
	const SDL_Point point = { SDLC_EventButtonIntX(event), SDLC_EventButtonIntY(event) };
	return SDLC_PointInRect(&point, &rect);
}

void LoadHeros()
{
	constexpr unsigned PortraitHeight = 76;
	ArtHero = LoadPcxSpriteList("ui_art\\heros", -static_cast<int>(PortraitHeight));
	if (!ArtHero)
		return;
	const uint16_t numPortraits = ClxSpriteList { *ArtHero }.numSprites();

	ArtHeroPortraitOrder.resize(GetNumPlayerClasses() + 1);
	for (size_t i = 0; i < GetNumPlayerClasses(); ++i) {
		const PlayerData &playerClassData = GetPlayerDataForClass(static_cast<HeroClass>(i));
		ArtHeroPortraitOrder[i] = playerClassData.portrait;
	}
	ArtHeroPortraitOrder.back() = 3;
	if (numPortraits >= 6) {
		ArtHeroPortraitOrder.back() = 5;
	}

	ArtHeroOverrides.resize(GetNumPlayerClasses() + 1);
	for (size_t i = 0; i <= GetNumPlayerClasses(); ++i) {
		char portraitPath[18];
		*BufCopy(portraitPath, "ui_art\\hero", i) = '\0';
		ArtHeroOverrides[i] = LoadPcx(portraitPath, /*transparentColor=*/std::nullopt, /*outPalette=*/nullptr, /*logError=*/false);
	}
}

void LoadUiGFX()
{
	ArtLogo = LoadPcxSpriteList("ui_art\\hf_logo2", /*numFrames=*/16, /*transparentColor=*/0, nullptr, false);
	if (!ArtLogo.has_value()) {
		ArtLogo = LoadPcxSpriteList("ui_art\\smlogo", /*numFrames=*/15, /*transparentColor=*/250);
	}
	DifficultyIndicator = LoadPcx("ui_art\\r1_gry", /*transparentColor=*/0);
	ArtFocus[FOCUS_SMALL] = LoadPcxSpriteList("ui_art\\focus16", /*numFrames=*/8, /*transparentColor=*/250);
	ArtFocus[FOCUS_MED] = LoadPcxSpriteList("ui_art\\focus", /*numFrames=*/8, /*transparentColor=*/250);
	ArtFocus[FOCUS_BIG] = LoadPcxSpriteList("ui_art\\focus42", /*numFrames=*/8, /*transparentColor=*/250);

	ArtCursor = LoadPcx("ui_art\\cursor", /*transparentColor=*/0);

	LoadHeros();
}

#ifdef __3DS__
std::unique_ptr<OwnedSurface> UiBottomBackgroundBuffer;
std::unique_ptr<OwnedSurface> UiTopBackgroundBuffer;
std::unique_ptr<OwnedSurface> UiMenuSymbol;
std::unique_ptr<OwnedSurface> UiMenuSymbolSource;
std::array<SDL_Color, 256> UiMenuSymbolSourcePalette {};
std::array<SDL_Color, 256> UiMenuSymbolPalette {};
bool UiMenuSymbolSpawn = false;
void Draw3DSMenuSymbol(const Surface &out)
{
	const bool spawn = gbIsSpawn && !gbIsHellfire;
	if (!UiMenuSymbolSource || UiMenuSymbolSpawn != spawn) {
		const auto art = LoadPcx(spawn ? "ui_art\\swmmenu" : "ui_art\\mainmenu", std::nullopt, UiMenuSymbolSourcePalette.data(), false);
		if (!art || (*art)[0].width() < 640 || (*art)[0].height() < 430) return;
		OwnedSurface original(640, 480);
		SDL_FillSurfaceRect(original.surface, nullptr, 0);
		RenderClxSprite(original, (*art)[0], { 0, 0 });
		const Size fit = CtrFitImage({640,226}, {320,240});
		UiMenuSymbolSource = std::make_unique<OwnedSurface>(fit);
		UiMenuSymbolSource->ScaleBlitFrom(original, MakeSdlRect(0,204,640,226), MakeSdlRect(0,0,fit.width,fit.height));
		UiMenuSymbolSpawn = spawn;
		UiMenuSymbol.reset();
	}
	if (!UiMenuSymbol || std::memcmp(UiMenuSymbolPalette.data(), logical_palette.data(), sizeof(UiMenuSymbolPalette)) != 0) {
		// Cache the native crop independently of the active menu palette.
		// Menu transitions only remap 320x113 pixels; no archive reads/decoding.
		std::array<uint8_t, 256> translation {};
		for (size_t i = 0; i < 256; ++i) {
			int best = 3 * 256 * 256;
			for (size_t j = 0; j < 256; ++j) {
				const int r = int(UiMenuSymbolSourcePalette[i].r) - logical_palette[j].r;
				const int g = int(UiMenuSymbolSourcePalette[i].g) - logical_palette[j].g;
				const int b = int(UiMenuSymbolSourcePalette[i].b) - logical_palette[j].b;
				const int distance = r*r + g*g + b*b;
				if (distance < best) { best = distance; translation[i] = static_cast<uint8_t>(j); }
			}
		}
		OwnedSurface native(320, 240);
		SDL_FillSurfaceRect(native.surface, nullptr, 0);
		const int left = (320 - UiMenuSymbolSource->w()) / 2;
		const int top = (240 - UiMenuSymbolSource->h()) / 2;
		for (int y = 0; y < UiMenuSymbolSource->h(); ++y)
			for (int x = 0; x < UiMenuSymbolSource->w(); ++x)
				*native.at(left + x, top + y) = translation[*UiMenuSymbolSource->at(x,y)];
		UiMenuSymbol = std::make_unique<OwnedSurface>(640,240);
		UiMenuSymbol->ScaleBlitFromPreservingDownscale(native, MakeSdlRect(0,0,320,240), MakeSdlRect(0,0,640,240));
		UiMenuSymbolPalette = logical_palette;
	}
	if (UiMenuSymbol)
		out.BlitFrom(*UiMenuSymbol, {0,0,640,240}, {(out.w()-640)/2,240});
}

void Prepare3DSMenuTitleBackground()
{
	UiTopBackgroundBuffer = nullptr;
	std::array<SDL_Color, 256> titlePalette {};
	// Read the original demon artwork from the player's game files, as the
	// title dialog does. No additional redistributed game asset is needed.
	const auto title = LoadPcx("ui_art\\title", std::nullopt, titlePalette.data(), false);
	if (!title || (*title)[0].width() < 640 || (*title)[0].height() < 480)
		return;
	OwnedSurface original(640, 480);
	RenderClxSprite(original, (*title)[0], { 0, 0 });
	OwnedSurface native(400, 240);
	native.BlitFrom(original, MakeSdlRect(120, 0, 400, 240), { 0, 0 });

	// Main-menu text keeps its own palette. Translate the title background
	// once on loading, preserving the demon's colors behind the flames.
	std::array<uint8_t, 256> translation {};
	for (size_t i = 0; i < translation.size(); ++i) {
		int bestDistance = 3 * 256 * 256;
		for (size_t j = 0; j < logical_palette.size(); ++j) {
			const int r = static_cast<int>(titlePalette[i].r) - logical_palette[j].r;
			const int g = static_cast<int>(titlePalette[i].g) - logical_palette[j].g;
			const int b = static_cast<int>(titlePalette[i].b) - logical_palette[j].b;
			const int distance = r * r + g * g + b * b;
			if (distance < bestDistance) {
				bestDistance = distance;
				translation[i] = static_cast<uint8_t>(j);
			}
		}
	}
	for (int y = 0; y < native.h(); ++y)
		for (int x = 0; x < native.w(); ++x)
			*native.at(x, y) = translation[*native.at(x, y)];
	UiTopBackgroundBuffer = std::make_unique<OwnedSurface>(640, 240);
	UiTopBackgroundBuffer->ScaleBlitFromPreservingDownscale(native,
	    MakeSdlRect(0, 0, 400, 240), MakeSdlRect(0, 0, 640, 240));
}

void Prepare3DSBackground()
{
	if (!gb3DSUseBottomBoxBackground || !ArtBackground) {
		UiBottomBackgroundBuffer = nullptr;
		UiTopBackgroundBuffer = nullptr;
		return;
	}
	Prepare3DSMenuTitleBackground();
	const ClxSprite sprite = (*ArtBackground)[0];
	if (sprite.height() < 480 || sprite.width() < 640) {
		UiBottomBackgroundBuffer = nullptr;
		UiTopBackgroundBuffer = nullptr;
		return;
	}

	if (!UiBottomBackgroundBuffer) {
		UiBottomBackgroundBuffer = std::make_unique<OwnedSurface>(640, 240);
	}

	OwnedSurface tempSurface(640, 480);
	SDL_FillSurfaceRect(tempSurface.surface, nullptr, 0);
	RenderClxSprite(tempSurface, sprite, { 0, 0 });

	SDL_FillSurfaceRect(UiBottomBackgroundBuffer->surface, nullptr, 0);

	static OwnedSurface native(320, 240);
	SDL_FillSurfaceRect(native.surface, nullptr, 0);
	const Size fit = CtrFitImage({ 640, 226 }, { 320, 240 });
	native.ScaleBlitFrom(tempSurface, MakeSdlRect(0, 204, 640, 226),
		MakeSdlRect((320 - fit.width) / 2, (240 - fit.height) / 2, fit.width, fit.height));
	UiBottomBackgroundBuffer->ScaleBlitFromPreservingDownscale(native,
		MakeSdlRect(0, 0, 320, 240), MakeSdlRect(0, 0, 640, 240));
}
#endif

} // namespace

#ifdef __3DS__
void UiReloadHeroPortraits()
{
	LoadHeros();
}
#endif

ClxSprite UiGetHeroDialogSprite(size_t heroClassIndex)
{
	return ArtHeroOverrides[heroClassIndex]
	    ? (*ArtHeroOverrides[heroClassIndex])[0]
	    : (*ArtHero)[ArtHeroPortraitOrder[heroClassIndex]];
}

void UnloadUiGFX()
{
#ifdef __3DS__
	UiBottomBackgroundBuffer = nullptr;
	UiTopBackgroundBuffer = nullptr;
	UiMenuSymbol = nullptr;
	UiMenuSymbolSource = nullptr;
#endif
	ArtHero = std::nullopt;
	for (OptionalOwnedClxSpriteList &override : ArtHeroOverrides)
		override = std::nullopt;
	ArtCursor = std::nullopt;
	for (auto &art : ArtFocus)
		art = std::nullopt;
	ArtLogo = std::nullopt;
	DifficultyIndicator = std::nullopt;
}

void UiInitialize()
{
	LoadUiGFX();

	if (ArtCursor) {
		if (!SDLC_HideCursor()) ErrSdl();
	}
}

void UiDestroy()
{
	UnloadFonts();
	UnloadUiGFX();
}

bool UiValidPlayerName(std::string_view name)
{
	if (name.empty())
		return false;

	// Currently only allow saving PlayerNameLength bytes as a player name, so if the name is too long we'd have to truncate it.
	// That said the input buffer is only 16 bytes long...
	if (name.size() > PlayerNameLength)
		return false;

	if (name.find_first_of(",<>%&\\\"?*#/: ") != name.npos)
		return false;

	// Only basic latin alphabet is supported for multiplayer characters to avoid rendering issues for players who do
	// not have fonts.mpq installed
	if (!c_all_of(name, IsBasicLatin))
		return false;

	const std::string_view bannedNames[] = {
		"gvdl",
		"dvou",
		"tiju",
		"cjudi",
		"bttipmf",
		"ojhhfs",
		"cmj{{bse",
		"benjo",
	};

	std::string buffer { name };
	for (char &character : buffer)
		character++;

	const std::string_view tempName { buffer };
	for (const std::string_view bannedName : bannedNames) {
		if (tempName.find(bannedName) != tempName.npos)
			return false;
	}

	return true;
}

Sint16 GetCenterOffset(Sint16 w, Sint16 bw)
{
	if (bw == 0) {
		bw = gnScreenWidth;
	}

	return (bw - w) / 2;
}

void UiLoadDefaultPalette()
{
	LoadPalette("ui_art\\diablo.pal");
	UpdateSystemPalette(logical_palette);
}

bool UiLoadBlackBackground()
{
	ArtBackground = std::nullopt;
#ifdef __3DS__
	UiBottomBackgroundBuffer = nullptr;
	UiTopBackgroundBuffer = nullptr;
#endif
	UiLoadDefaultPalette();
	UiOnBackgroundChange();
	return true;
}

void LoadBackgroundArt(const char *pszFile, int frames)
{
	ArtBackground = std::nullopt;
#ifdef __3DS__
	UiBottomBackgroundBuffer = nullptr;
	std::string_view filePath { pszFile != nullptr ? pszFile : "" };
	gb3DSBackgroundIsTitle = filePath.find("title") != std::string_view::npos || filePath.find("hf_logo1") != std::string_view::npos;
#endif
	ArtBackground = LoadPcxSpriteList(pszFile, static_cast<uint16_t>(frames), /*transparentColor=*/std::nullopt, logical_palette.data());
	if (!ArtBackground)
		return;

	UpdateSystemPalette(logical_palette);
#ifdef __3DS__
	Prepare3DSBackground();
#endif
	UiOnBackgroundChange();
}

void UiAddBackground(std::vector<std::unique_ptr<UiItemBase>> *vecDialog, bool showTitle)
{
	const SDL_Rect rect = MakeSdlRect(0, GetUIRectangle().position.y, 0, 0);
	if (ArtBackgroundWidescreen) {
		vecDialog->push_back(std::make_unique<UiImageClx>((*ArtBackgroundWidescreen)[0], rect, UiFlags::AlignCenter));
	}
	if (ArtBackground) {
		auto background = std::make_unique<UiImageClx>((*ArtBackground)[0], rect, UiFlags::AlignCenter);
		background->showTitleBackground = showTitle;
		vecDialog->push_back(std::move(background));
	}
}

void UiAddLogo(std::vector<std::unique_ptr<UiItemBase>> *vecDialog, int y)
{
	vecDialog->push_back(std::make_unique<UiImageAnimatedClx>(
	    *ArtLogo, MakeSdlRect(0, y, 0, 0), UiFlags::AlignCenter));
}

void UiFadeIn()
{
	if (HeadlessMode) return;
	UiUpdateFadePalette();
	if (DiabloUiSurface() == PalSurface) {
		BltFast(nullptr, nullptr);
	}
	RenderPresent();
}

namespace {
ClxSpriteList GetListSelectorSprites(int itemHeight)
{
	int size;
	if (itemHeight >= 42) {
		size = FOCUS_BIG;
	} else if (itemHeight >= 30) {
		size = FOCUS_MED;
	} else {
		size = FOCUS_SMALL;
	}
	return *ArtFocus[size];
}
} // namespace

#ifdef __3DS__
namespace {
void RenderCtrImage(ClxSprite sprite, SDL_Rect rect, bool centered, bool allowUpscale = false);
}
#endif

void DrawSelector(const SDL_Rect &rect)
{
	const ClxSpriteList sprites = GetListSelectorSprites(rect.h);
	const ClxSprite sprite = sprites[GetAnimationFrame(sprites.numSprites())];

	// TODO FOCUS_MED appears higher than the box
	const int y = rect.y + ((rect.h - static_cast<int>(sprite.height())) / 2);

	const Surface &out = Surface(DiabloUiSurface());
#ifdef __3DS__
	const int screenWidth = rect.y >= 240 ? 320 : 400;
	const int logicalWidth = (sprite.width() * 640 + screenWidth - 1) / screenWidth;
	RenderCtrImage(sprite, MakeSdlRect(rect.x, y, logicalWidth, sprite.height()), false);
	RenderCtrImage(sprite, MakeSdlRect(rect.x + rect.w - logicalWidth, y, logicalWidth, sprite.height()), false);
	return;
#endif
	RenderClxSprite(out, sprite, { rect.x, y });
	RenderClxSprite(out, sprite, { rect.x + rect.w - sprite.width(), y });
}

void UiClearScreen()
{
#ifdef __3DS__
	CtrWorldClearFrame();
	SDL_FillSurfaceRect(DiabloUiSurface(), nullptr, 0);
	if (!ArtBackground || !gb3DSBackgroundIsTitle)
		Draw3DSMenuSymbol(Surface(DiabloUiSurface()));
#else
	if (!ArtBackground || gnScreenWidth > (*ArtBackground)[0].width() || gnScreenHeight > (*ArtBackground)[0].height()) {
		SDL_FillSurfaceRect(DiabloUiSurface(), nullptr, 0);
	}
#endif
}

void UiPollAndRender(std::optional<tl::function_ref<bool(SDL_Event &)>> eventHandler)
{
	SDL_Event event;
	while (PollEvent(&event)) {
		if (eventHandler && (*eventHandler)(event))
			continue;
		if (!SDLC_ConvertEventToRenderCoordinates(renderer, &event)) {
			LogWarn(LogCategory::Application, "SDL_ConvertEventToRenderCoordinates: {}", SDL_GetError());
			SDL_ClearError();
		}
		UiFocusNavigation(&event);
		UiHandleEvents(&event);
	}
	HandleMenuAction(GetMenuHeldUpDownAction());
	UiRenderListItems();
	DrawMouse();
	UiFadeIn();

	// Must happen after at least one call to `UiFadeIn` with non-zero fadeValue.
	// `UiFadeIn` reinitializes the hardware cursor only for fadeValue > 0.
	if (IsHardwareCursor() && fadeValue != 0)
		SetHardwareCursorVisible(ControlDevice == ControlTypes::KeyboardAndMouse);

#ifdef __3DS__
	// Keyboard blocks until input is finished
	// so defer until after render and fade-in
	if (fadeValue == 256) ctr_vkbdFlush();
#endif

	discord_manager::UpdateMenu();
}

namespace {

void Render(const UiText &uiText)
{
	const Surface &out = Surface(DiabloUiSurface());
	DrawString(out, uiText.GetText(), MakeRectangle(uiText.m_rect),
	    { .flags = uiText.GetFlags() | UiFlags::FontSizeDialog });
}

#ifdef __3DS__
void FitCtrUiText(std::string_view text, int width, CtrTextScale scale, UiFlags &flags, int &spacing)
{
	// Keep every letter and native glyph pixel. Tighten spacing first, then
	// use a smaller bitmap font when a translation is still too wide.
	constexpr UiFlags fonts = UiFlags::FontSize12 | UiFlags::FontSize24 | UiFlags::FontSize30 | UiFlags::FontSize42 | UiFlags::FontSize46 | UiFlags::FontSizeDialog;
	while (spacing > 0 && GetLineWidth(text, GetFontSizeFromUiFlags(flags), spacing, nullptr, scale) > width)
		--spacing;
	if (GetLineWidth(text, GetFontSizeFromUiFlags(flags), spacing, nullptr, scale) <= width)
		return;
	if (GetFontSizeFromUiFlags(flags) > GameFont24)
		flags = (flags & ~fonts) | UiFlags::FontSize24;
	if (GetLineWidth(text, GetFontSizeFromUiFlags(flags), spacing, nullptr, scale) > width)
		flags = (flags & ~fonts) | UiFlags::FontSize12;
}
#endif

void Render(const UiArtText &uiArtText)
{
	const Surface &out = Surface(DiabloUiSurface());
	UiFlags flags = uiArtText.GetFlags();
	int spacing = uiArtText.GetSpacing();
#ifdef __3DS__
	const std::string_view text = uiArtText.GetText();
	if (uiArtText.m_rect.h <= 40 && text.find('\n') == std::string_view::npos) {
		const CtrTextScale scale = uiArtText.m_rect.y >= 240 ? CtrTextScale::BottomScreen : CtrTextScale::TopScreen;
		FitCtrUiText(text, uiArtText.m_rect.w, scale, flags, spacing);
	}
#endif
	DrawString(out, uiArtText.GetText(), MakeRectangle(uiArtText.m_rect),
	    { .flags = flags, .spacing = spacing, .lineHeight = uiArtText.GetLineHeight() });
}

#ifdef __3DS__
// Draw into physical pixel coordinates first, then encode each pixel on the
// global logical canvas grid. The presenter restores it without filtering.
void RenderCtrImage(ClxSprite sprite, SDL_Rect rect, bool centered, bool allowUpscale)
{
	const Surface &out = Surface(DiabloUiSurface());
	const bool bottom = rect.y >= 240;
	const int screenWidth = bottom ? 320 : 400;
	const int screenY = bottom ? 240 : 0;
	const int nativeX = rect.x * screenWidth / 640;
	const int areaWidth = rect.w > 0 ? rect.w * screenWidth / 640 : screenWidth;
	const int areaHeight = rect.h > 0 ? rect.h : 240 - (rect.y - screenY);
	const Size sourceSize { sprite.width(), sprite.height() };
	const Size bounds { areaWidth, areaHeight };
	const Size enlarged = allowUpscale ? CtrEnlargeImage(sourceSize, bounds) : Size { 0, 0 };
	const Size size = enlarged.width > 0 ? enlarged : CtrFitImage(sourceSize, bounds);
	if (size.width <= 0 || size.height <= 0) return;
	const int x = nativeX + (centered ? (areaWidth - size.width) / 2 : 0);
	const int y = rect.y + (rect.h > 0 ? (rect.h - size.height) / 2 : 0);
	static std::optional<OwnedSurface> scratch;
	if (!scratch || scratch->w() != sprite.width() || scratch->h() != sprite.height())
		scratch.emplace(sprite.width(), sprite.height());
	SDL_FillSurfaceRect(scratch->surface, nullptr, 0);
	RenderClxSprite(*scratch, sprite, { 0, 0 });
	const int firstX = CtrNativeColumn(std::max(x, 0), screenWidth);
	const int lastX = CtrNativeColumn(std::min(x + size.width, screenWidth), screenWidth);
	if (firstX >= lastX)
		return;
	std::array<int16_t, 640> srcCols {};
	for (int dstX = firstX; dstX < lastX; ++dstX) {
		const int imageX = CtrInverseColumn(dstX, screenWidth) - x;
		srcCols[dstX] = (imageX >= 0 && imageX < size.width)
		    ? static_cast<int16_t>(imageX * sprite.width() / size.width)
		    : -1;
	}
	for (int dstY = std::max(y, screenY); dstY < std::min(y + size.height, screenY + 240); ++dstY) {
		const uint8_t *src = scratch->at(0, (dstY - y) * sprite.height() / size.height);
		uint8_t *dst = out.at(0, dstY);
		for (int dstX = firstX; dstX < lastX; ++dstX) {
			const int16_t sx = srcCols[dstX];
			if (sx < 0) continue;
			const uint8_t color = src[sx];
			if (color != 0) dst[dstX] = color;
		}
	}
}
#endif

void Render(const UiImageClx &uiImage)
{
	const ClxSprite sprite = uiImage.sprite();
	int x = uiImage.m_rect.x;
	if (uiImage.isCentered()) {
		x += GetCenterOffset(sprite.width(), uiImage.m_rect.w);
	}
#ifdef __3DS__
	if (ArtBackground && sprite == (*ArtBackground)[0] && sprite.height() >= 480) {
		const Surface &out = Surface(DiabloUiSurface());
		if (gb3DSUseBottomBoxBackground) {
			SDL_Rect topRect = MakeSdlRect(0, 0, out.w(), 240);
			SDL_FillSurfaceRect(out.surface, &topRect, 0);

			if (!UiBottomBackgroundBuffer) {
				Prepare3DSBackground();
			}
			if (uiImage.showTitleBackground && UiTopBackgroundBuffer)
				out.BlitFrom(*UiTopBackgroundBuffer, { 0, 0, 640, 240 }, { 0, 0 });
			if (UiBottomBackgroundBuffer) {
				out.BlitFrom(*UiBottomBackgroundBuffer, { 0, 0, 640, 240 }, { (out.w() - 640) / 2, 240 });
			} else {
				SDL_Rect bottomRect = MakeSdlRect(0, 240, out.w(), 240);
				SDL_FillSurfaceRect(out.surface, &bottomRect, 0);
			}
			return;
		}
		if (gb3DSBackgroundIsTitle) {
			static std::unique_ptr<OwnedSurface> cachedTitleTop;
			static const void *cachedTitleSpriteData = nullptr;
			if (!cachedTitleTop || cachedTitleSpriteData != sprite.pixelData()) {
				OwnedSurface titleScratch(640, 480);
				SDL_FillSurfaceRect(titleScratch.surface, nullptr, 0);
				RenderClxSprite(titleScratch, sprite, { 0, 0 });
				OwnedSurface titleTop(400, 240);
				titleTop.BlitFrom(titleScratch, MakeSdlRect(120, 0, 400, 240), { 0, 0 });
				cachedTitleTop = std::make_unique<OwnedSurface>(640, 240);
				cachedTitleTop->ScaleBlitFromPreservingDownscale(titleTop, MakeSdlRect(0, 0, 400, 240), MakeSdlRect(0, 0, 640, 240));
				cachedTitleSpriteData = sprite.pixelData();
			}
			out.BlitFrom(*cachedTitleTop, { 0, 0, 640, 240 }, { 0, 0 });
			SDL_Rect bottomRect = MakeSdlRect(0, 240, out.w(), 240);
			SDL_FillSurfaceRect(out.surface, &bottomRect, 0);
			Draw3DSMenuSymbol(out);
			return;
		}
		// Share the menu watermark across hero, settings and network screens.
		SDL_Rect topRect = MakeSdlRect(0, 0, out.w(), 240);
		SDL_FillSurfaceRect(out.surface, &topRect, 0);
		return;
	}

	RenderCtrImage(sprite, uiImage.m_rect, uiImage.isCentered(), uiImage.allowsUpscale());
	return;
#endif
	RenderClxSprite(Surface(DiabloUiSurface()), sprite, { x, uiImage.m_rect.y });
}

void Render(const UiImageAnimatedClx &uiImage)
{
	const ClxSprite sprite = uiImage.sprite(GetAnimationFrame(uiImage.numFrames()));
#ifdef __3DS__
	RenderCtrImage(sprite, uiImage.m_rect, uiImage.isCentered());
	return;
#endif
	int x = uiImage.m_rect.x;
	if (uiImage.isCentered()) {
		x += GetCenterOffset(sprite.width(), uiImage.m_rect.w);
	}
	RenderClxSprite(Surface(DiabloUiSurface()), sprite, { x, uiImage.m_rect.y });
}

void Render(const UiArtTextButton &uiButton)
{
	const Surface &out = Surface(DiabloUiSurface());
	DrawString(out, uiButton.GetText(), MakeRectangle(uiButton.m_rect), { .flags = uiButton.GetFlags() });
}

void Render(const UiList &uiList)
{
	const Surface &out = Surface(DiabloUiSurface());

	for (std::size_t i = listOffset; i < uiList.m_vecItems.size() && (i - listOffset) < ListViewportSize; ++i) {
		const SDL_Rect rect = uiList.itemRect(static_cast<int>(i - listOffset));
		const UiListItem &item = *uiList.GetItem(i);
		if (i == SelectedItem)
			DrawSelector(rect);

		const bool doubleWidth =
#ifdef __3DS__
		    (out.w() >= 640 && rect.y >= 240);
#else
		    false;
#endif
		#ifdef __3DS__
		const CtrTextScale textScale = rect.y >= 240 ? CtrTextScale::BottomScreen : CtrTextScale::TopScreen;
		const int screenWidth = rect.y >= 240 ? 320 : 400;
		const int selectorWidth = (GetListSelectorSprites(rect.h)[0].width() * 640 + screenWidth - 1) / screenWidth + 8;
#else
		const bool textScale = doubleWidth;
		const int selectorWidth = GetListSelectorSprites(rect.h)[0].width();
#endif
		const Rectangle rectangle = MakeRectangle(rect).inset(
		    Displacement(selectorWidth, 0));

		UiFlags uiFlags = uiList.GetFlags() | item.uiFlags;
#ifdef __3DS__
		if (item.columns) {
			const int valueWidth = item.columnValueWidth;
			const Rectangle nameRect { rectangle.position, { rectangle.size.width - valueWidth - 12, rectangle.size.height } };
			const Rectangle valueRect { { rectangle.position.x + rectangle.size.width - valueWidth, rectangle.position.y }, { valueWidth, rectangle.size.height } };
			const std::string wrapped = WordWrapString(item.m_text.str(), nameRect.size.width, GameFont12, 0, doubleWidth);
			DrawString(out, wrapped, nameRect, { .flags = UiFlags::FontSize12 | UiFlags::ColorUiGold | UiFlags::VerticalCenter, .spacing = 0, .lineHeight = 14 });
			const std::string wrappedValue = WordWrapString(item.rightText, valueWidth, GameFont12, 0, doubleWidth);
			DrawString(out, wrappedValue, valueRect, { .flags = UiFlags::FontSize12 | UiFlags::ColorUiSilver | UiFlags::AlignRight | UiFlags::VerticalCenter, .spacing = 0, .lineHeight = 14 });
			continue;
		}
#endif
		std::string_view text = item.m_text.str();
		int spacing = uiList.GetSpacing();
#ifdef __3DS__
		FitCtrUiText(text, rectangle.size.width, textScale, uiFlags, spacing);
#endif
		const GameFontTables fontSize = GetFontSizeFromUiFlags(uiFlags);
		while (GetLineWidth(text, fontSize, spacing, nullptr, textScale) > rectangle.size.width) {
			text = std::string_view(text.data(), FindLastUtf8Symbols(text));
		}

		if (item.args.empty()) {
			DrawString(out, text, rectangle, { .flags = uiFlags, .spacing = spacing });
		} else {
			DrawStringWithColors(out, text, item.args, rectangle, { .flags = uiFlags, .spacing = spacing });
		}
	}
}

void Render(const UiScrollbar &uiSb)
{
	const Surface out = Surface(DiabloUiSurface());

	// Bar background (tiled):
	{
		const int bgY = uiSb.m_rect.y + uiSb.m_arrow[0].height();
		const int bgH = DownArrowRect(uiSb).y - bgY;
		const Surface backgroundOut = out.subregion(uiSb.m_rect.x, bgY, ScrollBarBgWidth, bgH);
		int y = 0;
		while (y < bgH) {
			RenderClxSprite(backgroundOut, uiSb.m_bg, { 0, y });
			y += uiSb.m_bg.height();
		}
	}

	// Arrows:
	{
		const SDL_Rect rect = UpArrowRect(uiSb);
		const auto frame = static_cast<uint16_t>(scrollBarState.upArrowPressed ? ScrollBarArrowFrame_UP_ACTIVE : ScrollBarArrowFrame_UP);
		RenderClxSprite(out.subregion(rect.x, 0, ScrollBarArrowWidth, out.h()), uiSb.m_arrow[frame], { 0, rect.y });
	}
	{
		const SDL_Rect rect = DownArrowRect(uiSb);
		const auto frame = static_cast<uint16_t>(scrollBarState.downArrowPressed ? ScrollBarArrowFrame_DOWN_ACTIVE : ScrollBarArrowFrame_DOWN);
		RenderClxSprite(out.subregion(rect.x, 0, ScrollBarArrowWidth, out.h()), uiSb.m_arrow[frame], { 0, rect.y });
	}

	// Thumb:
	if (SelectedItemMax > 0) {
		const SDL_Rect rect = ThumbRect(uiSb, SelectedItem, SelectedItemMax + 1);
		RenderClxSprite(out, uiSb.m_thumb, { rect.x, rect.y });
	}
}

void Render(const UiEdit &uiEdit)
{
	DrawSelector(uiEdit.m_rect);

	// To simulate padding we inset the region used to draw text in an edit control
	#ifdef __3DS__
	const int screenWidth = uiEdit.m_rect.y >= 240 ? 320 : 400;
	const int padding = (GetListSelectorSprites(uiEdit.m_rect.h)[0].width() * 640 + screenWidth - 1) / screenWidth + 12;
#else
	const int padding = 43;
#endif
	const Rectangle rect = MakeRectangle(uiEdit.m_rect).inset({ padding, 1 });

	const Surface &out = Surface(DiabloUiSurface());
	DrawString(out, uiEdit.m_value, rect,
	    {
	        .flags = uiEdit.GetFlags(),
	        .cursorPosition = static_cast<int>(uiEdit.m_cursor.position),
	        .highlightRange = { static_cast<int>(uiEdit.m_cursor.selection.begin), static_cast<int>(uiEdit.m_cursor.selection.end) },
	        .highlightColor = 126,
	    });
}

bool HandleMouseEventArtTextButton(const SDL_Event &event, const UiArtTextButton *uiButton)
{
	if (event.type != SDL_EVENT_MOUSE_BUTTON_UP || event.button.button != SDL_BUTTON_LEFT) {
		return false;
	}

	uiButton->Activate();
	return true;
}

bool HandleMouseEventList(const SDL_Event &event, UiList *uiList)
{
	if (event.button.button != SDL_BUTTON_LEFT)
		return false;

	if (!IsAnyOf(event.type, SDL_EVENT_MOUSE_BUTTON_UP, SDL_EVENT_MOUSE_BUTTON_DOWN)) {
		return false;
	}

	std::size_t index = uiList->indexAt(event.button.y);
	if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
		uiList->Press(index);
		return true;
	}

	if (event.type == SDL_EVENT_MOUSE_BUTTON_UP && !uiList->IsPressed(index)) {
		return false;
	}

	index += listOffset;
	const bool hasFocusCallback = gfnListFocus != nullptr;
	const Uint32 ticksNow = SDL_GetTicks();
	const bool recentlyClickedSameItem = hasFocusCallback && lastListClickIndex == index && ticksNow - lastListClickTicks <= ListDoubleClickTimeMs;
#ifndef USE_SDL1
	const bool sdlReportedDoubleClick = event.button.clicks >= 2;
#else
	const bool sdlReportedDoubleClick = false;
#endif
	const bool doubleClicked = recentlyClickedSameItem || sdlReportedDoubleClick;
	lastListClickIndex = index;
	lastListClickTicks = ticksNow;

	if (hasFocusCallback && SelectedItem != index) {
		UiFocus(index, true, false);
		return true;
	}

	if (hasFocusCallback && !doubleClicked) {
		return true;
	}

	if (HasAnyOf(uiList->GetItem(index)->uiFlags, UiFlags::ElementHidden | UiFlags::ElementDisabled))
		return false;
	SelectedItem = index;
	UiFocusNavigationSelect();

	return true;
}

bool HandleMouseEventScrollBar(const SDL_Event &event, const UiScrollbar *uiSb)
{
	if (event.button.button != SDL_BUTTON_LEFT)
		return false;
	if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) {
		if (scrollBarState.upArrowPressed && IsInsideRect(event, UpArrowRect(*uiSb))) {
			UiFocusUp();
			return true;
		}
		if (scrollBarState.downArrowPressed && IsInsideRect(event, DownArrowRect(*uiSb))) {
			UiFocusDown();
			return true;
		}
	} else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
		if (IsInsideRect(event, BarRect(*uiSb))) {
			// Scroll up or down based on thumb position.
			const SDL_Rect thumbRect = ThumbRect(*uiSb, SelectedItem, SelectedItemMax + 1);
			if (event.button.y < thumbRect.y) {
				UiFocusPageUp();
			} else if (event.button.y > thumbRect.y + thumbRect.h) {
				UiFocusPageDown();
			}
			return true;
		}
		if (IsInsideRect(event, UpArrowRect(*uiSb))) {
			scrollBarState.upArrowPressed = true;
			return true;
		}
		if (IsInsideRect(event, DownArrowRect(*uiSb))) {
			scrollBarState.downArrowPressed = true;
			return true;
		}
	}
	return false;
}

bool HandleMouseEvent(const SDL_Event &event, UiItemBase *item)
{
	if (item->IsNotInteractive() || !IsInsideRect(event, item->m_rect))
		return false;
	switch (item->GetType()) {
	case UiType::ArtTextButton:
		return HandleMouseEventArtTextButton(event, static_cast<UiArtTextButton *>(item));
	case UiType::Button:
		return HandleMouseEventButton(event, static_cast<UiButton *>(item));
	case UiType::List:
		return HandleMouseEventList(event, static_cast<UiList *>(item));
	case UiType::Scrollbar:
		return HandleMouseEventScrollBar(event, static_cast<UiScrollbar *>(item));
	default:
		return false;
	}
}

} // namespace

void UiRenderItem(const UiItemBase &item)
{
	if (item.IsHidden())
		return;
	switch (item.GetType()) {
	case UiType::Text:
		Render(static_cast<const UiText &>(item));
		break;
	case UiType::ArtText:
		Render(static_cast<const UiArtText &>(item));
		break;
	case UiType::ImageClx:
		Render(static_cast<const UiImageClx &>(item));
		break;
	case UiType::ImageAnimatedClx:
		Render(static_cast<const UiImageAnimatedClx &>(item));
		break;
	case UiType::ArtTextButton:
		Render(static_cast<const UiArtTextButton &>(item));
		break;
	case UiType::Button:
		RenderButton(static_cast<const UiButton &>(item));
		break;
	case UiType::List:
		Render(static_cast<const UiList &>(item));
		break;
	case UiType::Scrollbar:
		Render(static_cast<const UiScrollbar &>(item));
		break;
	case UiType::Edit:
		Render(static_cast<const UiEdit &>(item));
		break;
	}
}

void UiRenderItems(const std::vector<UiItemBase *> &items)
{
	for (const UiItemBase *item : items)
		UiRenderItem(*item);
}

void UiRenderItems(const std::vector<std::unique_ptr<UiItemBase>> &items)
{
	for (const std::unique_ptr<UiItemBase> &item : items)
		UiRenderItem(*item);
}

bool UiItemMouseEvents(SDL_Event *event, const std::vector<UiItemBase *> &items)
{
	if (items.empty()) {
		return false;
	}

	bool handled = false;
	for (const auto &item : items) {
		if (HandleMouseEvent(*event, item)) {
			handled = true;
			break;
		}
	}

	if (event->type == SDL_EVENT_MOUSE_BUTTON_UP && event->button.button == SDL_BUTTON_LEFT) {
		scrollBarState.downArrowPressed = scrollBarState.upArrowPressed = false;
		for (const auto &item : items) {
			if (item->IsType(UiType::Button)) {
				HandleGlobalMouseUpButton(static_cast<UiButton *>(item));
			} else if (item->IsType(UiType::List)) {
				static_cast<UiList *>(item)->Release();
			}
		}
	}

	return handled;
}

bool UiItemMouseEvents(SDL_Event *event, const std::vector<std::unique_ptr<UiItemBase>> &items)
{
	if (items.empty()) {
		return false;
	}

	bool handled = false;
	for (const auto &item : items) {
		if (HandleMouseEvent(*event, item.get())) {
			handled = true;
			break;
		}
	}

	if (event->type == SDL_EVENT_MOUSE_BUTTON_UP && event->button.button == SDL_BUTTON_LEFT) {
		scrollBarState.downArrowPressed = scrollBarState.upArrowPressed = false;
		for (const auto &item : items) {
			if (item->IsType(UiType::Button)) {
				HandleGlobalMouseUpButton(static_cast<UiButton *>(item.get()));
			} else if (item->IsType(UiType::List)) {
				static_cast<UiList *>(item.get())->Release();
			}
		}
	}

	return handled;
}

void DrawMouse()
{
	if (ControlDevice != ControlTypes::KeyboardAndMouse || IsHardwareCursor() || !ArtCursor)
		return;
	const Surface &out = Surface(DiabloUiSurface());
#ifdef __3DS__
	RenderCtrImage((*ArtCursor)[0], MakeSdlRect(MousePosition.x, MousePosition.y, 0, 0), false);
	return;
#endif
	RenderClxSprite(out, (*ArtCursor)[0], MousePosition);
}
} // namespace devilution

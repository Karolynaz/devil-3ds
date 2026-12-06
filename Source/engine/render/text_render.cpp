/**
 * @file text_render.cpp
 *
 * Text rendering.
 */
#include "text_render.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <variant>

#include <ankerl/unordered_dense.h>

#include "DiabloUI/ui_flags.hpp"
#include "engine/clx_sprite.hpp"
#include "engine/load_cel.hpp"
#include "engine/load_clx.hpp"
#include "engine/load_file.hpp"
#include "engine/load_pcx.hpp"
#include "engine/point.hpp"
#include "engine/rectangle.hpp"
#include "engine/render/clx_render.hpp"
#include "engine/render/primitive_render.hpp"
#include "engine/surface.hpp"
#include "engine/ticks.hpp"
#include "game_mode.hpp"
#include "utils/algorithm/container.hpp"
#include "utils/format.hpp"
#include "utils/is_of.hpp"
#include "utils/language.h"
#include "utils/log.hpp"
#include "utils/sdl_compat.h"
#include "utils/str_cat.hpp"
#include "utils/utf8.hpp"
namespace devilution {

OptionalOwnedClxSpriteList pSPentSpn2Cels;

namespace {

constexpr char32_t ZWSP = U'\u200B'; // Zero-width space

struct OwnedFontStack {
	OptionalOwnedClxSpriteList baseFont;
	OptionalOwnedClxSpriteList overrideFont;
};

struct FontStack {
	OptionalClxSpriteList baseFont;
	OptionalClxSpriteList overrideFont;

	FontStack() = default;

	explicit FontStack(const OwnedFontStack &owned)
	{
		if (owned.baseFont.has_value()) baseFont.emplace(*owned.baseFont);
		if (owned.overrideFont.has_value()) overrideFont.emplace(*owned.overrideFont);
	}

	[[nodiscard]] bool has_value() const // NOLINT(readability-identifier-naming)
	{
		return baseFont.has_value() || overrideFont.has_value();
	}

	[[nodiscard]] ClxSprite glyph(size_t i) const
	{
		if (overrideFont.has_value()) {
			ClxSprite overrideGlyph = (*overrideFont)[i];
			if (overrideGlyph.width() != 0) return overrideGlyph;
		}
		return (*baseFont)[i];
	}
};

ankerl::unordered_dense::map<uint32_t, OwnedFontStack> Fonts;

std::array<int, 6> FontSizes = { 12, 24, 30, 42, 46, 22 };
constexpr std::array<int, 6> LineHeights = { 12, 26, 38, 42, 50, 22 };
constexpr int SmallFontTallLineHeight = 16;
std::array<int, 6> BaseLineOffset = { -3, -2, -3, -6, -7, 3 };

std::array<const char *, 19> ColorTranslations = {
	"fonts\\goldui.trn",
	"fonts\\grayui.trn",
	"fonts\\golduis.trn",
	"fonts\\grayuis.trn",

	nullptr, // ColorDialogWhite
	nullptr, // ColorDialogRed
	"fonts\\yellow.trn",

	nullptr,
	"fonts\\black.trn",

	"fonts\\white.trn",
	"fonts\\whitegold.trn",
	"fonts\\red.trn",
	"fonts\\blue.trn",
	"fonts\\orange.trn",

	"fonts\\buttonface.trn",
	"fonts\\buttonpushed.trn",
	"fonts\\gamedialogwhite.trn",
	"fonts\\gamedialogyellow.trn",
	"fonts\\gamedialogred.trn",
};

std::array<std::optional<std::array<uint8_t, 256>>, 19> ColorTranslationsData;

text_color GetColorFromFlags(UiFlags flags)
{
	if (HasAnyOf(flags, UiFlags::ColorWhite))
		return ColorWhite;
	if (HasAnyOf(flags, UiFlags::ColorBlue))
		return ColorBlue;
	if (HasAnyOf(flags, UiFlags::ColorOrange))
		return ColorOrange;
	if (HasAnyOf(flags, UiFlags::ColorRed))
		return ColorRed;
	if (HasAnyOf(flags, UiFlags::ColorBlack))
		return ColorBlack;
	if (HasAnyOf(flags, UiFlags::ColorGold))
		return ColorGold;
	if (HasAnyOf(flags, UiFlags::ColorUiGold))
		return ColorUiGold;
	if (HasAnyOf(flags, UiFlags::ColorUiSilver))
		return ColorUiSilver;
	if (HasAnyOf(flags, UiFlags::ColorUiGoldDark))
		return ColorUiGoldDark;
	if (HasAnyOf(flags, UiFlags::ColorUiSilverDark))
		return ColorUiSilverDark;
	if (HasAnyOf(flags, UiFlags::ColorDialogWhite))
		return gbRunGame ? ColorInGameDialogWhite : ColorDialogWhite;
	if (HasAnyOf(flags, UiFlags::ColorDialogYellow))
		return ColorInGameDialogYellow;
	if (HasAnyOf(flags, UiFlags::ColorDialogRed))
		return ColorInGameDialogRed;
	if (HasAnyOf(flags, UiFlags::ColorYellow))
		return ColorYellow;
	if (HasAnyOf(flags, UiFlags::ColorButtonface))
		return ColorButtonface;
	if (HasAnyOf(flags, UiFlags::ColorButtonpushed))
		return ColorButtonpushed;

	return ColorWhitegold;
}

uint16_t GetUnicodeRow(char32_t codePoint)
{
	return static_cast<uint32_t>(codePoint) >> 8;
}

bool IsCJK(uint16_t row)
{
	return row >= 0x30 && row <= 0x9f;
}

bool IsHangul(uint16_t row)
{
	return row >= 0xac && row <= 0xd7;
}

bool IsSmallFontTallRow(uint16_t row)
{
	return IsCJK(row) || IsHangul(row);
}

void GetFontPath(GameFontTables size, uint16_t row, std::string_view ext, char *out)
{
	*BufCopy(out, "fonts\\", FontSizes[size], "-", AsHexPad2(row), ext) = '\0';
}

void GetFontPath(std::string_view language_code, GameFontTables size, uint16_t row, std::string_view ext, char *out)
{
	*BufCopy(out, "fonts\\", language_code, "\\", FontSizes[size], "-", AsHexPad2(row), ext) = '\0';
}

uint32_t GetFontId(GameFontTables size, uint16_t row)
{
	return (size << 16) | row;
}

FontStack LoadFont(GameFontTables size, text_color color, uint16_t row)
{
	if (ColorTranslations[color] != nullptr && !ColorTranslationsData[color]) {
		ColorTranslationsData[color].emplace();
		LoadFileInMem(ColorTranslations[color], *ColorTranslationsData[color]);
	}

	const uint32_t fontId = GetFontId(size, row);
	auto hotFont = Fonts.find(fontId);
	if (hotFont != Fonts.end()) {
		return FontStack(hotFont->second);
	}

	OwnedFontStack &font = Fonts[fontId];
	char path[32];

	// Load language-specific glyphs:
	const std::string_view languageCode = GetLanguageCode();
	const std::string_view lang = languageCode.substr(0, 2);
	if (lang == "zh" || lang == "ja" || lang == "ko"
	    || (lang == "tr" && row == 0)) {
		GetFontPath(languageCode, size, row, ".clx", &path[0]);
		font.overrideFont = LoadOptionalClx(path);
	}

	// Load the base glyphs:
	GetFontPath(size, row, ".clx", &path[0]);
	font.baseFont = LoadOptionalClx(path);

#ifndef UNPACKED_MPQS
	if (!font.baseFont.has_value()) {
		// Could be an old devilutionx.mpq or fonts.mpq with PCX instead of CLX.
		//
		// We'll show an error elsewhere (in `CheckArchivesUpToDate`) and we need to load
		// the font files to display it.
		char pcxPath[32];
		GetFontPath(size, row, "", &pcxPath[0]);
		font.baseFont = LoadPcxSpriteList(pcxPath, /*numFramesOrFrameHeight=*/256, /*transparentColor=*/1);
	}
#endif

	if (!font.baseFont.has_value()) {
		LogError("Error loading font: {}", path);
	}

	return FontStack(font);
}

class CurrentFont {
public:
	FontStack fontStack;

	[[nodiscard]] ClxSprite glyph(size_t i) const
	{
		return fontStack.glyph(i);
	}

	bool load(GameFontTables size, text_color color, char32_t next)
	{
		const uint32_t unicodeRow = GetUnicodeRow(next);
		if (unicodeRow == currentUnicodeRow_ && hasAttemptedLoad_) {
			return true;
		}

		fontStack = LoadFont(size, color, unicodeRow);
		hasAttemptedLoad_ = true;
		currentUnicodeRow_ = unicodeRow;

		return fontStack.has_value();
	}

	void clear()
	{
		hasAttemptedLoad_ = false;
	}

private:
	bool hasAttemptedLoad_ = false;
	uint32_t currentUnicodeRow_ = 0;
};

#ifdef __3DS__
inline int ScaleCharWidth(int w, CtrTextScale scale)
{
	switch (scale) {
	case CtrTextScale::TopScreen:
		return (w * 8) / 5;
	case CtrTextScale::BottomScreen:
		return w * 2;
	default:
		return w;
	}
}

inline int ScaleSpacing(int sp, CtrTextScale scale)
{
	switch (scale) {
	case CtrTextScale::TopScreen:
		return (sp * 8 + 2) / 5;
	case CtrTextScale::BottomScreen:
		return sp * 2;
	default:
		return sp;
	}
}

inline int ScaleBoundary(int x, CtrTextScale scale)
{
	switch (scale) {
	case CtrTextScale::TopScreen: {
		const int scaled = x * 8;
		return scaled >= 0 ? scaled / 5 : (scaled - 4) / 5;
	}
	case CtrTextScale::BottomScreen:
		return x * 2;
	default:
		return x;
	}
}

// Round line widths up so a line fits at every native sampling phase.
inline int ScaleNativeWidth(int width, CtrTextScale scale)
{
	if (scale == CtrTextScale::TopScreen)
		return width >= 0 ? (width * 8 + 4) / 5 : -((-width * 8) / 5);
	return ScaleBoundary(width, scale);
}

inline int NativeOriginFromCanvasX(int x)
{
	const int numerator = x * 5;
	return numerator >= 0 ? (numerator + 7) / 8 : numerator / 8;
}

inline int CanvasXFromNativeOrigin(int x)
{
	// Return the first canvas coordinate whose snapped origin is x.
	const int numerator = (x - 1) * 8;
	return (numerator >= 0 ? numerator / 5 : (numerator - 4) / 5) + 1;
}

inline int AdvanceTextX(const Surface &out, int x, int glyphWidth, int spacing, CtrTextScale scale)
{
	if (scale == CtrTextScale::TopScreen) {
		const int globalX = out.region.x + x;
		const int nextNativeX = NativeOriginFromCanvasX(globalX) + glyphWidth + spacing;
		return CanvasXFromNativeOrigin(nextNativeX) - out.region.x;
	}
	return x + ScaleCharWidth(glyphWidth, scale) + ScaleSpacing(spacing, scale);
}

inline int GlyphEndX(const Surface &out, int x, int glyphWidth, CtrTextScale scale)
{
	return AdvanceTextX(out, x, glyphWidth, 0, scale);
}
#endif

void DrawFont(const Surface &out, Point position, ClxSprite glyph, text_color color, bool outline,
#ifdef __3DS__
    CtrTextScale scale = CtrTextScale::None
#else
    bool doubleWidth = false
#endif
)
{
#ifdef __3DS__
	if (scale != CtrTextScale::None) {
		const int w = glyph.width();
		const int h = glyph.height();
		if (w > 0 && h > 0) {
			// Align the glyph to the physical sampling grid, including subregion
			// offsets. Relative 8:5 expansion can otherwise lose narrow strokes.
			const int globalX = out.region.x + position.x;
			const int nativeOrigin = NativeOriginFromCanvasX(globalX);
			const auto boundary = [&](int x) {
				return scale == CtrTextScale::TopScreen
				    ? ScaleBoundary(nativeOrigin + x, scale) - out.region.x
				    : position.x + ScaleBoundary(x, scale);
			};
			std::array<int16_t, 70> bxLut {};
			const bool useBxLut = (w + 2) < static_cast<int>(bxLut.size());
			if (useBxLut) {
				for (int i = 0; i <= w + 2; ++i)
					bxLut[i] = static_cast<int16_t>(boundary(i - 1));
			}
			auto getBx = [&](int ox) -> int {
				return useBxLut ? bxLut[ox + 1] : boundary(ox);
			};
			if (outline) {
				static OwnedSurface outlineSurface(66, 66);
				if (outlineSurface.w() < w + 2 || outlineSurface.h() < h + 2) {
					outlineSurface = OwnedSurface(std::max(66, w + 2), std::max(66, h + 2));
				}
				// Index 1 is a sentinel. The outline renderer writes index 0, which
				// is opaque black for the outline but transparent for the glyph.
				for (int row = 0; row < h + 2; ++row)
					std::memset(outlineSurface.at(0, row), 1, static_cast<size_t>(w + 2));
				ClxDrawOutlineSkipColorZero(outlineSurface, 0, { 1, h }, glyph);
				const int outW = out.w();
				const int outH = out.h();
				for (int y = 0; y < h + 2; ++y) {
					const uint8_t *srcRow = outlineSurface.at(0, y);
					const int dstY = position.y + y - 1;
					if (dstY < 0 || dstY >= outH)
						continue;
					uint8_t *dstRow = &out[{ 0, dstY }];
					for (int x = 0; x < w + 2; ++x) {
						if (srcRow[x] != 0)
							continue;
						const int outlineX = x - 1;
						const int dstX0 = getBx(outlineX);
						const int dstX1 = getBx(outlineX + 1);
						for (int dstX = dstX0; dstX < dstX1; ++dstX) {
							if (dstX >= 0 && dstX < outW)
								dstRow[dstX] = 0;
						}
					}
				}
			}
			static OwnedSurface glyphSurface(64, 64);
			if (glyphSurface.w() < w || glyphSurface.h() < h) {
				glyphSurface = OwnedSurface(std::max(64, w), std::max(64, h));
			}
			for (int row = 0; row < h; ++row)
				std::memset(glyphSurface.at(0, row), 0, static_cast<size_t>(w));

			if (!gbRunGame && color == ColorWhite) {
				static constexpr auto MenuWhiteTranslation = [] {
					std::array<uint8_t, 256> translation {};
					for (size_t i = 0; i < translation.size(); ++i)
						translation[i] = static_cast<uint8_t>(i);
					for (int shade = 0; shade < 16; ++shade)
						translation[192 + shade] = static_cast<uint8_t>(224 + shade / 3);
					return translation;
				}();
				RenderClxSpriteWithTRN(glyphSurface, glyph, { 0, 0 }, MenuWhiteTranslation.data());
			} else if (ColorTranslationsData[color]) {
				RenderClxSpriteWithTRN(glyphSurface, glyph, { 0, 0 }, ColorTranslationsData[color]->data());
			} else {
				RenderClxSprite(glyphSurface, glyph, { 0, 0 });
			}

			const int outW = out.w();
			const int outH = out.h();
			for (int y = 0; y < h; ++y) {
				const int dstY = position.y + y;
				if (dstY < 0 || dstY >= outH) continue;
				const uint8_t *srcRow = glyphSurface.at(0, y);
				uint8_t *dstRow = &out[{ 0, dstY }];
				for (int x = 0; x < w; ++x) {
					const uint8_t c = srcRow[x];
					if (c != 0) {
						if (scale == CtrTextScale::BottomScreen) {
							const int dstX0 = position.x + 2 * x;
							const int dstX1 = dstX0 + 1;
							if (dstX0 >= 0 && dstX0 < outW) dstRow[dstX0] = c;
							if (dstX1 >= 0 && dstX1 < outW) dstRow[dstX1] = c;
						} else {
							const int dstX0 = getBx(x);
							const int dstX1 = getBx(x + 1);
							for (int dx = dstX0; dx < dstX1; ++dx) {
								if (dx >= 0 && dx < outW) dstRow[dx] = c;
							}
						}
					}
				}
			}
			return;
		}
	}
#endif
	if (outline) {
		ClxDrawOutlineSkipColorZero(out, 0, { position.x, position.y + glyph.height() - 1 }, glyph);
	}
#ifdef __3DS__
	if (!gbRunGame && color == ColorWhite) {
		// Font ink uses indices 192..207. The menu palette's neutral ramp is
		// 224..238; white.trn instead targets the in-game palette and produces
		// colored noise here. Use the bright end of the menu ramp, retaining
		// shading without changing transparency or the gold menu text.
		static constexpr auto MenuWhiteTranslation = [] {
			std::array<uint8_t, 256> translation {};
			for (size_t i = 0; i < translation.size(); ++i)
				translation[i] = static_cast<uint8_t>(i);
			for (int shade = 0; shade < 16; ++shade)
				translation[192 + shade] = static_cast<uint8_t>(224 + shade / 3);
			return translation;
		}();
		RenderClxSpriteWithTRN(out, glyph, position, MenuWhiteTranslation.data());
		return;
	}
#endif
	if (ColorTranslationsData[color]) {
		RenderClxSpriteWithTRN(out, glyph, position, ColorTranslationsData[color]->data());
	} else {
		RenderClxSprite(out, glyph, position);
	}
}

bool IsFullWidthPunct(char32_t c)
{
	return IsAnyOf(c, U'，', U'、', U'。', U'？', U'！');
}

bool IsBreakAllowed(char32_t codepoint, char32_t nextCodepoint)
{
	return IsFullWidthPunct(codepoint) && !IsFullWidthPunct(nextCodepoint);
}

std::size_t CountNewlines(std::string_view fmt, const DrawStringFormatArg *args, std::size_t argsLen)
{
	std::size_t result = c_count(fmt, '\n');
	for (std::size_t i = 0; i < argsLen; ++i) {
		if (std::holds_alternative<std::string_view>(args[i].value()))
			result += c_count(args[i].GetFormatted(), '\n');
	}
	return result;
}

class FmtArgParser {
public:
	FmtArgParser(std::string_view fmt,
	    DrawStringFormatArg *args,
	    size_t len,
	    size_t offset = 0)
	    : fmt_(fmt)
	    , args_(args)
	    , len_(len)
	    , next_(offset)
	{
	}

	std::optional<std::size_t> operator()(std::string_view &rest)
	{
		std::optional<std::size_t> result;
		if (rest[0] != '{')
			return result;

		const std::size_t closingBracePos = rest.find('}', 1);
		if (closingBracePos == std::string_view::npos) {
			LogError("Unclosed format argument: {}", fmt_);
			return result;
		}

		std::size_t fmtLen;
		bool positional;
		if (closingBracePos == 2 && rest[1] >= '0' && rest[1] <= '9') {
			result = rest[1] - '0';
			fmtLen = 3;
			positional = true;
		} else {
			result = next_++;
			fmtLen = closingBracePos + 1;
			positional = false;
		}
		if (!result) {
			LogError("Unsupported format argument: {}", rest);
		} else if (*result >= len_) {
			LogError("Not enough format arguments, {} given for: {}", len_, fmt_);
			result = std::nullopt;
		} else {
			if (!args_[*result].HasFormatted()) {
				const auto fmtStr = positional ? "{}" : std::string_view(rest.data(), fmtLen);
				args_[*result].SetFormatted(FormatRuntime(fmtStr, std::get<int>(args_[*result].value())));
			}
			rest.remove_prefix(fmtLen);
		}
		return result;
	}

	[[nodiscard]] size_t offset() const
	{
		return next_;
	}

private:
	std::string_view fmt_;
	DrawStringFormatArg *args_;
	std::size_t len_;
	std::size_t next_;
};

bool ContainsSmallFontTallCodepoints(std::string_view text)
{
	for (char32_t next : Utf8CodePoints(text)) {
		if (next == Utf8DecodeError)
			break;
		if (next == ZWSP)
			continue;
		if (IsSmallFontTallRow(GetUnicodeRow(next)))
			return true;
	}
	return false;
}

int GetLineHeight(std::string_view fmt, DrawStringFormatArg *args, std::size_t argsLen, GameFontTables fontIndex)
{
	constexpr std::array<int, 6> LineHeights = { 12, 26, 38, 42, 50, 22 };
	if (fontIndex == GameFont12 && IsSmallFontTall()) {
		FmtArgParser fmtArgParser { fmt, args, argsLen };
		std::string_view rest = fmt;
		while (!rest.empty()) {
			const std::optional<std::size_t> fmtArgPos = fmtArgParser(rest);
			if (fmtArgPos) {
				if (ContainsSmallFontTallCodepoints(args[*fmtArgPos].GetFormatted())) {
					return SmallFontTallLineHeight;
				}
				continue;
			}
			const char32_t cp = ConsumeFirstUtf8CodePoint(&rest);
			if (cp == Utf8DecodeError) break;
			if (cp == ZWSP) continue;
			if (IsSmallFontTallRow(GetUnicodeRow(cp))) return SmallFontTallLineHeight;
		}
	}
	return LineHeights[fontIndex];
}

Surface ClipSurface(const Surface &out, Rectangle rect)
{
	if (rect.size.height == 0) {
		return out.subregion(0, 0, std::min(rect.position.x + rect.size.width, out.w()), out.h());
	}
	return out.subregion(0, 0,
	    std::min(rect.position.x + rect.size.width, out.w()),
	    std::min(rect.position.y + rect.size.height, out.h()));
}

#ifdef __3DS__
template <typename Measure>
int AdjustCtrSpacingToFitHorizontally(int maxSpacing, int charactersInLine, int availableWidth, int &lineWidth, Measure measure)
{
	if (charactersInLine < 2) {
		lineWidth = measure(maxSpacing);
		return maxSpacing;
	}
	for (int spacing = maxSpacing; spacing >= -1; --spacing) {
		lineWidth = measure(spacing);
		if (lineWidth <= availableWidth)
			return spacing;
	}
	lineWidth = measure(-1);
	return -1;
}
#endif

int AdjustSpacingToFitHorizontally(int &lineWidth, int maxSpacing, int charactersInLine, int availableWidth)
{
	if (lineWidth <= availableWidth || charactersInLine < 2)
		return maxSpacing;

	const int overhang = lineWidth - availableWidth;
	const int spacingRedux = (overhang + charactersInLine - 2) / (charactersInLine - 1);
	const int minAllowedSpacing = -1;
	const int allowedRedux = std::max(0, maxSpacing - minAllowedSpacing);
	const int actualRedux = std::min(spacingRedux, allowedRedux);
	lineWidth -= actualRedux * (charactersInLine - 1);
	return maxSpacing - actualRedux;
}

void MaybeWrap(Point &characterPosition, int characterWidth, int rightMargin, int initialX, int lineHeight)
{
	if (characterPosition.x + characterWidth > rightMargin) {
		characterPosition.x = initialX;
		characterPosition.y += lineHeight;
	}
}

int GetLineStartX(UiFlags flags, const Rectangle &rect, int lineWidth)
{
	if (HasAnyOf(flags, UiFlags::AlignCenter)) {
		return std::max(rect.position.x, rect.position.x + ((rect.size.width - lineWidth) / 2));
	}
	if (HasAnyOf(flags, UiFlags::AlignRight))
		return rect.position.x + rect.size.width - lineWidth;
	return rect.position.x;
}
#ifdef __3DS__
int GetCtrLineStartX(UiFlags flags, const Rectangle &rect, int lineWidth, CtrTextScale scale)
{
	return scale == CtrTextScale::None
	    ? GetLineStartX(flags, rect, lineWidth)
	    : std::max(rect.position.x, GetLineStartX(flags, rect, lineWidth));
}
#endif

void DrawLine(
    const Surface &out,
    std::string_view text,
    Point characterPosition,
    Rectangle rect,
    UiFlags flags,
    int curSpacing,
    GameFontTables size,
    text_color color,
    bool outline,
    const TextRenderOptions &opts,
    size_t lineStartPos,
    int totalWidth,
#ifdef __3DS__
    CtrTextScale scale = CtrTextScale::None
#else
    bool doubleWidth = false
#endif
)
{
	CurrentFont currentFont;

	size_t currentPos = 0;

	const auto maybeDrawCursor = [&]() {
		const auto byteIndex = static_cast<int>(lineStartPos + currentPos);
		Point position = characterPosition;
		if (opts.cursorPosition == byteIndex) {
			if (GetAnimationFrame(2, 500) != 0 || opts.cursorStatic) {
				FontStack baseFont = LoadFont(size, color, 0);
				if (baseFont.has_value()) {
#ifdef __3DS__
					DrawFont(out, position, baseFont.glyph('|'), color, outline, scale);
#else
					DrawFont(out, position, baseFont.glyph('|'), color, outline, doubleWidth);
#endif
				}
			}
			if (opts.renderedCursorPositionOut != nullptr) {
				*opts.renderedCursorPositionOut = position;
			}
		}
	};

	// Start from the beginning of the line
#ifdef __3DS__
	characterPosition.x = GetCtrLineStartX(flags, rect, totalWidth, scale);
#else
	characterPosition.x = GetLineStartX(flags, rect, totalWidth);
#endif

	for (auto it = Utf8CodePoints(text).begin(), itEnd = Utf8CodePoints(text).end();
	     it != itEnd; ++it) {
		char32_t c = *it;
		if (c == Utf8DecodeError) break;
		const auto cpLen = it.size();
		if (c == ZWSP) {
			currentPos += cpLen;
			continue;
		}

		if (!currentFont.load(size, color, c)) {
			c = U'?';
			if (!currentFont.load(size, color, c)) {
				app_fatal("Missing fonts");
			}
		}
		const uint8_t frame = c & 0xFF;

		const ClxSprite glyph = currentFont.glyph(frame);
		const int glyphW = glyph.width();
#ifndef __3DS__
		const int charWidth = doubleWidth ? glyphW * 2 : glyphW;
#endif

		const auto byteIndex = static_cast<int>(lineStartPos + currentPos);

		// Draw highlight
		if (byteIndex >= opts.highlightRange.begin && byteIndex < opts.highlightRange.end) {
			const bool lastInRange = static_cast<int>(byteIndex + cpLen) == opts.highlightRange.end;
#ifdef __3DS__
			const int highlightWidth = AdvanceTextX(out, characterPosition.x, glyphW, lastInRange ? 0 : curSpacing, scale) - characterPosition.x;
#else
			const int highlightWidth = charWidth + (lastInRange ? 0 : curSpacing);
#endif
			FillRect(out, characterPosition.x, characterPosition.y, highlightWidth, glyph.height(), opts.highlightColor);
		}

#ifdef __3DS__
		DrawFont(out, characterPosition, glyph, color, outline, scale);
#else
		DrawFont(out, characterPosition, glyph, color, outline, doubleWidth);
#endif
		maybeDrawCursor();

		// Move to the next position.
#ifdef __3DS__
		characterPosition.x = AdvanceTextX(out, characterPosition.x, glyphW, curSpacing, scale);
#else
		characterPosition.x += charWidth + curSpacing;
#endif
		currentPos += cpLen;
	}
	assert(currentPos == text.size());
	maybeDrawCursor();
}

#ifdef __3DS__
// Spacing is measured in native pixels; the complete line is scaled once.
int GetLineWidthWithScaledSpacing(std::string_view text, GameFontTables size, int spacing, int *charactersInLine, CtrTextScale scale)
{
	return GetLineWidth(text, size, spacing, charactersInLine, scale);
}

int GetLineWidthWithScaledSpacing(std::string_view fmt, DrawStringFormatArg *args, size_t argsLen, size_t argsOffset,
    GameFontTables size, int spacing, int *charactersInLine, std::optional<size_t> firstArgOffset, CtrTextScale scale)
{
	return GetLineWidth(fmt, args, argsLen, argsOffset, size, spacing, charactersInLine, firstArgOffset, scale);
}
#endif

uint32_t DoDrawString(const Surface &out, std::string_view text, Rectangle rect, Point &characterPosition,
    int lineWidth, int charactersInLine, int rightMargin, int bottomMargin, GameFontTables size, text_color color, bool outline,
    TextRenderOptions &opts,
#ifdef __3DS__
    CtrTextScale scale = CtrTextScale::None
#else
    bool doubleWidth = false
#endif
)
{
	CurrentFont currentFont;
#ifdef __3DS__
	const int effectiveBaseSpacing = opts.spacing;
#else
	const int effectiveBaseSpacing = doubleWidth ? opts.spacing * 2 : opts.spacing;
#endif
	int curSpacing = effectiveBaseSpacing;
	if (HasAnyOf(opts.flags, UiFlags::KerningFitSpacing)) {
#ifdef __3DS__
		curSpacing = AdjustCtrSpacingToFitHorizontally(effectiveBaseSpacing, charactersInLine, rect.size.width, lineWidth,
		    [&](int spacing) { return GetLineWidthWithScaledSpacing(text, size, spacing, nullptr, scale); });
#else
		curSpacing = AdjustSpacingToFitHorizontally(lineWidth, effectiveBaseSpacing, charactersInLine, rect.size.width);
#endif
		if (curSpacing != effectiveBaseSpacing && HasAnyOf(opts.flags, UiFlags::AlignCenter | UiFlags::AlignRight)) {
#ifdef __3DS__
			const int adjustedLineWidth = GetLineWidthWithScaledSpacing(text, size, curSpacing, &charactersInLine, scale);
#else
			const int adjustedLineWidth = GetLineWidth(text, size, curSpacing, &charactersInLine, doubleWidth);
#endif
#ifdef __3DS__
			characterPosition.x = GetCtrLineStartX(opts.flags, rect, adjustedLineWidth, scale);
#else
			characterPosition.x = GetLineStartX(opts.flags, rect, adjustedLineWidth);
#endif
		}
	}

	char32_t next;
	std::string_view remaining = text;
	size_t cpLen;

	// Track line boundaries
	size_t lineStartPos = 0;
	size_t lineEndPos = 0;

	const auto drawLine = [&]() {
		std::string_view lineText = text.substr(lineStartPos, lineEndPos - lineStartPos);
		if (!lineText.empty()) {
			DrawLine(
			    out,
			    lineText,
			    characterPosition,
			    rect,
			    opts.flags,
			    curSpacing,
			    size,
			    color,
			    outline,
			    opts,
			    lineStartPos,
			    lineWidth,
#ifdef __3DS__
			    scale
#else
			    doubleWidth
#endif
			);
		}
	};

	for (; !remaining.empty() && remaining[0] != '\0'
	     && (next = DecodeFirstUtf8CodePoint(remaining, &cpLen)) != Utf8DecodeError;
	     remaining.remove_prefix(cpLen)) {
		if (next == ZWSP)
			continue;

		if (!currentFont.load(size, color, next)) {
			next = U'?';
			if (!currentFont.load(size, color, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const uint16_t glyphW = currentFont.glyph(frame).width();
#ifndef __3DS__
		const uint16_t width = doubleWidth ? glyphW * 2 : glyphW;
#endif
		bool shouldWrap = next == U'\n';
#ifdef __3DS__
		shouldWrap = shouldWrap || GlyphEndX(out, characterPosition.x, glyphW, scale) > rightMargin;
#else
		shouldWrap = shouldWrap || characterPosition.x + width > rightMargin;
#endif
		if (shouldWrap) {
			lineEndPos = text.size() - remaining.size();

			drawLine();

			const int nextLineY = characterPosition.y + opts.lineHeight;
			if (nextLineY >= bottomMargin)
				break;
			characterPosition.y = nextLineY;

			if (HasAnyOf(opts.flags, UiFlags::KerningFitSpacing)) {
#ifdef __3DS__
				int nextLineWidth = GetLineWidthWithScaledSpacing(remaining.substr(cpLen), size, effectiveBaseSpacing, &charactersInLine, scale);
#else
				int nextLineWidth = GetLineWidth(remaining.substr(cpLen), size, effectiveBaseSpacing, &charactersInLine, doubleWidth);
#endif
#ifdef __3DS__
				curSpacing = AdjustCtrSpacingToFitHorizontally(effectiveBaseSpacing, charactersInLine, rect.size.width, nextLineWidth,
				    [&](int spacing) { return GetLineWidthWithScaledSpacing(remaining.substr(cpLen), size, spacing, nullptr, scale); });
#else
				curSpacing = AdjustSpacingToFitHorizontally(nextLineWidth, effectiveBaseSpacing, charactersInLine, rect.size.width);
#endif
			}

			if (HasAnyOf(opts.flags, UiFlags::AlignCenter | UiFlags::AlignRight)) {
				// A newline belongs to the previous line; include only a wrapped glyph.
#ifdef __3DS__
				if (next == U'\n') {
					lineWidth = GetLineWidthWithScaledSpacing(remaining.substr(cpLen), size, curSpacing, nullptr, scale);
				} else {
					lineWidth = GetLineWidthWithScaledSpacing(remaining, size, curSpacing, nullptr, scale);
				}
#else
				lineWidth = next == U'\n' ? 0 : width;
				if (remaining.size() > cpLen)
					lineWidth += (next == U'\n' ? 0 : curSpacing) + GetLineWidth(remaining.substr(cpLen), size, curSpacing, nullptr, doubleWidth);
#endif
			}
#ifdef __3DS__
			characterPosition.x = GetCtrLineStartX(opts.flags, rect, lineWidth, scale);
#else
			characterPosition.x = GetLineStartX(opts.flags, rect, lineWidth);
#endif

			// Start a new line
			lineStartPos = next == U'\n' ? (text.size() - remaining.size() + cpLen) : (text.size() - remaining.size());
			lineEndPos = lineStartPos;

			if (next == U'\n')
				continue;
		}

		// Update end position as we add characters
		lineEndPos = text.size() - remaining.size() + cpLen;

		// Update position for the next character
#ifdef __3DS__
		characterPosition.x = AdvanceTextX(out, characterPosition.x, glyphW, curSpacing, scale);
#else
		characterPosition.x += width + curSpacing;
#endif
	}

	// Draw any remaining characters in the last line
	if (lineStartPos < lineEndPos) {
		drawLine();
	}

	return static_cast<uint32_t>(remaining.data() - text.data());
}

} // namespace

void LoadSmallSelectionSpinner()
{
	pSPentSpn2Cels = LoadCel("data\\pentspn2", 12);
}

void UnloadFonts()
{
	Fonts.clear();
}

#ifdef __3DS__
int GetLineWidth(std::string_view text, GameFontTables size, int spacing, int *charactersInLine, CtrTextScale scale)
{
	int lineWidth = 0;
	CurrentFont currentFont;
	uint32_t codepoints = 0;
	const int effectiveSpacing = spacing;
	for (char32_t next : Utf8CodePoints(text)) {
		if (next == Utf8DecodeError)
			break;
		if (next == ZWSP)
			continue;

		if (next == U'\n')
			break;

		if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
			next = U'?';
			if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const int glyphW = currentFont.glyph(frame).width();
		lineWidth += glyphW + effectiveSpacing;
		++codepoints;
	}
	if (charactersInLine != nullptr)
		*charactersInLine = codepoints;

	return lineWidth != 0 ? ScaleNativeWidth(lineWidth - effectiveSpacing, scale) : 0;
}

int GetLineWidth(std::string_view text, GameFontTables size, int spacing, int *charactersInLine, bool doubleWidth)
{
	return GetLineWidth(text, size, spacing, charactersInLine, DoubleWidthToScale(doubleWidth));
}
#else
int GetLineWidth(std::string_view text, GameFontTables size, int spacing, int *charactersInLine, bool doubleWidth)
{
	int lineWidth = 0;
	CurrentFont currentFont;
	uint32_t codepoints = 0;
	const int effectiveSpacing = doubleWidth ? spacing * 2 : spacing;
	for (char32_t next : Utf8CodePoints(text)) {
		if (next == Utf8DecodeError)
			break;
		if (next == ZWSP)
			continue;

		if (next == U'\n')
			break;

		if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
			next = U'?';
			if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const int glyphW = currentFont.glyph(frame).width();
		lineWidth += (doubleWidth ? glyphW * 2 : glyphW) + effectiveSpacing;
		++codepoints;
	}
	if (charactersInLine != nullptr)
		*charactersInLine = codepoints;

	return lineWidth != 0 ? (lineWidth - effectiveSpacing) : 0;
}
#endif

bool IsConsumed(std::string_view s) { return s.empty() || s[0] == '\0'; };

#ifdef __3DS__
int GetLineWidth(std::string_view fmt, DrawStringFormatArg *args, std::size_t argsLen, size_t argsOffset, GameFontTables size, int spacing, int *charactersInLine,
    std::optional<size_t> firstArgOffset, CtrTextScale scale)
{
	int lineWidth = 0;
	CurrentFont currentFont;
	const int effectiveSpacing = spacing;

	uint32_t codepoints = 0;
	char32_t prev = U'\0';
	char32_t next;
	std::string_view remaining = fmt;
	FmtArgParser fmtArgParser { fmt, args, argsLen, argsOffset };
	size_t cpLen;

	// The current formatted argument value being processed.
	std::string_view curFormatted;

	// The string that we're currently processing: either `remaining` or `curFormatted`.
	std::string_view *str;

	if (firstArgOffset.has_value()) {
		curFormatted = args[argsOffset - 1].GetFormatted().substr(*firstArgOffset);
	}

	for (; !(IsConsumed(curFormatted) && IsConsumed(remaining));
	     str->remove_prefix(cpLen), prev = next) {
		const bool isProcessingFormatArgValue = !IsConsumed(curFormatted);
		str = isProcessingFormatArgValue ? &curFormatted : &remaining;
		next = DecodeFirstUtf8CodePoint(*str, &cpLen);
		if (next == Utf8DecodeError) break;

		// {{ and }} escapes in fmt.
		if (!isProcessingFormatArgValue && (prev == U'{' || prev == U'}') && prev == next) continue;
		// ZWSP are line-breaking opportunities that can otherwise be skipped for rendering as they have 0-width.
		if (next == ZWSP) continue;
		if (next == U'\n') break;

		if (!isProcessingFormatArgValue) {
			const std::optional<std::size_t> fmtArgPos = fmtArgParser(*str);
			if (fmtArgPos.has_value()) {
				// `fmtArgParser` has already consumed `*str`. Ensure the loop doesn't consume any more.
				cpLen = 0;
				// The loop assigns `prev = next`.
				// We reset it to U'\0' to ensure that {{ and }} escapes are not processed accross
				// the boundary of the format string and a formatted value.
				next = U'\0';
				currentFont.clear();
				const DrawStringFormatArg &arg = args[*fmtArgPos];
				curFormatted = arg.GetFormatted();
				continue;
			}
		}

		if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
			next = U'?';
			if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const int glyphW = currentFont.glyph(frame).width();
		lineWidth += glyphW + effectiveSpacing;
		++codepoints;
	}
	if (charactersInLine != nullptr)
		*charactersInLine = codepoints;

	return lineWidth != 0 ? ScaleNativeWidth(lineWidth - effectiveSpacing, scale) : 0;
}

int GetLineWidth(std::string_view fmt, DrawStringFormatArg *args, std::size_t argsLen, size_t argsOffset, GameFontTables size, int spacing, int *charactersInLine,
    std::optional<size_t> firstArgOffset, bool doubleWidth)
{
	return GetLineWidth(fmt, args, argsLen, argsOffset, size, spacing, charactersInLine, firstArgOffset, DoubleWidthToScale(doubleWidth));
}
#else
int GetLineWidth(std::string_view fmt, DrawStringFormatArg *args, std::size_t argsLen, size_t argsOffset, GameFontTables size, int spacing, int *charactersInLine,
    std::optional<size_t> firstArgOffset, bool doubleWidth)
{
	int lineWidth = 0;
	CurrentFont currentFont;
	const int effectiveSpacing = doubleWidth ? spacing * 2 : spacing;

	uint32_t codepoints = 0;
	char32_t prev = U'\0';
	char32_t next;
	std::string_view remaining = fmt;
	FmtArgParser fmtArgParser { fmt, args, argsLen, argsOffset };
	size_t cpLen;

	// The current formatted argument value being processed.
	std::string_view curFormatted;

	// The string that we're currently processing: either `remaining` or `curFormatted`.
	std::string_view *str;

	if (firstArgOffset.has_value()) {
		curFormatted = args[argsOffset - 1].GetFormatted().substr(*firstArgOffset);
	}

	for (; !(IsConsumed(curFormatted) && IsConsumed(remaining));
	     str->remove_prefix(cpLen), prev = next) {
		const bool isProcessingFormatArgValue = !IsConsumed(curFormatted);
		str = isProcessingFormatArgValue ? &curFormatted : &remaining;
		next = DecodeFirstUtf8CodePoint(*str, &cpLen);
		if (next == Utf8DecodeError) break;

		// {{ and }} escapes in fmt.
		if (!isProcessingFormatArgValue && (prev == U'{' || prev == U'}') && prev == next) continue;
		// ZWSP are line-breaking opportunities that can otherwise be skipped for rendering as they have 0-width.
		if (next == ZWSP) continue;
		if (next == U'\n') break;

		if (!isProcessingFormatArgValue) {
			const std::optional<std::size_t> fmtArgPos = fmtArgParser(*str);
			if (fmtArgPos.has_value()) {
				// `fmtArgParser` has already consumed `*str`. Ensure the loop doesn't consume any more.
				cpLen = 0;
				// The loop assigns `prev = next`.
				// We reset it to U'\0' to ensure that {{ and }} escapes are not processed accross
				// the boundary of the format string and a formatted value.
				next = U'\0';
				currentFont.clear();
				const DrawStringFormatArg &arg = args[*fmtArgPos];
				curFormatted = arg.GetFormatted();
				continue;
			}
		}

		if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
			next = U'?';
			if (!currentFont.load(size, text_color::ColorDialogWhite, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const int glyphW = currentFont.glyph(frame).width();
		lineWidth += (doubleWidth ? glyphW * 2 : glyphW) + effectiveSpacing;
		++codepoints;
	}
	if (charactersInLine != nullptr)
		*charactersInLine = codepoints;

	return lineWidth != 0 ? (lineWidth - effectiveSpacing) : 0;
}
#endif

int GetLineHeight(std::string_view text, GameFontTables fontIndex)
{
	if (fontIndex == GameFont12 && IsSmallFontTall() && ContainsSmallFontTallCodepoints(text)) {
		return SmallFontTallLineHeight;
	}
	return LineHeights[fontIndex];
}

#ifdef __3DS__
std::string WordWrapString(std::string_view text, unsigned width, GameFontTables size, int spacing, CtrTextScale scale)
{
	std::string output;
	if (text.empty() || text[0] == '\0')
		return output;

	output.reserve(text.size());
	const char *begin = text.data();
	const char *processedEnd = text.data();
	std::string_view::size_type lastBreakablePos = std::string_view::npos;
	std::size_t lastBreakableLen = 0;
	unsigned lineWidth = 0;
	CurrentFont currentFont;
	const int effectiveSpacing = spacing;

	char32_t codepoint = U'\0'; // the current codepoint
	char32_t nextCodepoint;     // the next codepoint
	std::size_t nextCodepointLen;
	std::string_view remaining = text;
	nextCodepoint = DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen);
	do {
		codepoint = nextCodepoint;
		const std::size_t codepointLen = nextCodepointLen;
		if (codepoint == Utf8DecodeError)
			break;
		remaining.remove_prefix(codepointLen);
		nextCodepoint = !remaining.empty() ? DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen) : U'\0';

		if (codepoint == U'\n') { // Existing line break, scan next line
			lastBreakablePos = std::string_view::npos;
			lineWidth = 0;
			output.append(processedEnd, remaining.data());
			processedEnd = remaining.data();
			continue;
		}

		if (codepoint != ZWSP) {
			const uint8_t frame = codepoint & 0xFF;
			if (!currentFont.load(size, text_color::ColorDialogWhite, codepoint)) {
				codepoint = U'?';
				if (!currentFont.load(size, text_color::ColorDialogWhite, codepoint)) {
					app_fatal("Missing fonts");
				}
			}

			const int glyphW = currentFont.glyph(frame).width();
			lineWidth += glyphW + effectiveSpacing;
		}

		if (IsBreakableWhitespace(codepoint)) {
			lastBreakablePos = remaining.data() - begin - codepointLen;
			lastBreakableLen = codepointLen;
			continue;
		}

		if (ScaleNativeWidth(lineWidth - effectiveSpacing, scale) <= static_cast<int>(width)) {
			if (IsBreakAllowed(codepoint, nextCodepoint)) {
				lastBreakablePos = remaining.data() - begin;
				lastBreakableLen = 0;
			}

			continue; // String is still within the limit, continue to the next symbol
		}

		if (lastBreakablePos == std::string_view::npos) { // Single word longer than width
			lastBreakablePos = remaining.data() - begin - codepointLen;
			lastBreakableLen = 0;
		}

		// Break line and continue to next line
		const char *end = &text[lastBreakablePos];
		output.append(processedEnd, end);
		output += '\n';

		// Restart from the beginning of the new line.
		remaining = text.substr(lastBreakablePos + lastBreakableLen);
		processedEnd = remaining.data();
		lastBreakablePos = std::string_view::npos;
		lineWidth = 0;
		nextCodepoint = !remaining.empty() ? DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen) : U'\0';
	} while (!remaining.empty() && remaining[0] != '\0');
	output.append(processedEnd, remaining.data());
	return output;
}

std::string WordWrapString(std::string_view text, unsigned width, GameFontTables size, int spacing, bool doubleWidth)
{
	return WordWrapString(text, width, size, spacing, DoubleWidthToScale(doubleWidth));
}
#else
std::string WordWrapString(std::string_view text, unsigned width, GameFontTables size, int spacing, bool doubleWidth)
{
	std::string output;
	if (text.empty() || text[0] == '\0')
		return output;

	output.reserve(text.size());
	const char *begin = text.data();
	const char *processedEnd = text.data();
	std::string_view::size_type lastBreakablePos = std::string_view::npos;
	std::size_t lastBreakableLen = 0;
	unsigned lineWidth = 0;
	CurrentFont currentFont;
	const int effectiveSpacing = doubleWidth ? spacing * 2 : spacing;

	char32_t codepoint = U'\0'; // the current codepoint
	char32_t nextCodepoint;     // the next codepoint
	std::size_t nextCodepointLen;
	std::string_view remaining = text;
	nextCodepoint = DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen);
	do {
		codepoint = nextCodepoint;
		const std::size_t codepointLen = nextCodepointLen;
		if (codepoint == Utf8DecodeError)
			break;
		remaining.remove_prefix(codepointLen);
		nextCodepoint = !remaining.empty() ? DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen) : U'\0';

		if (codepoint == U'\n') { // Existing line break, scan next line
			lastBreakablePos = std::string_view::npos;
			lineWidth = 0;
			output.append(processedEnd, remaining.data());
			processedEnd = remaining.data();
			continue;
		}

		if (codepoint != ZWSP) {
			const uint8_t frame = codepoint & 0xFF;
			if (!currentFont.load(size, text_color::ColorDialogWhite, codepoint)) {
				codepoint = U'?';
				if (!currentFont.load(size, text_color::ColorDialogWhite, codepoint)) {
					app_fatal("Missing fonts");
				}
			}

			const int glyphW = currentFont.glyph(frame).width();
			lineWidth += (doubleWidth ? glyphW * 2 : glyphW) + effectiveSpacing;
		}

		if (IsBreakableWhitespace(codepoint)) {
			lastBreakablePos = remaining.data() - begin - codepointLen;
			lastBreakableLen = codepointLen;
			continue;
		}

		if (lineWidth - effectiveSpacing <= width) {
			if (IsBreakAllowed(codepoint, nextCodepoint)) {
				lastBreakablePos = remaining.data() - begin;
				lastBreakableLen = 0;
			}

			continue; // String is still within the limit, continue to the next symbol
		}

		if (lastBreakablePos == std::string_view::npos) { // Single word longer than width
			lastBreakablePos = remaining.data() - begin - codepointLen;
			lastBreakableLen = 0;
		}

		// Break line and continue to next line
		const char *end = &text[lastBreakablePos];
		output.append(processedEnd, end);
		output += '\n';

		// Restart from the beginning of the new line.
		remaining = text.substr(lastBreakablePos + lastBreakableLen);
		processedEnd = remaining.data();
		lastBreakablePos = std::string_view::npos;
		lineWidth = 0;
		nextCodepoint = !remaining.empty() ? DecodeFirstUtf8CodePoint(remaining, &nextCodepointLen) : U'\0';
	} while (!remaining.empty() && remaining[0] != '\0');
	output.append(processedEnd, remaining.data());
	return output;
}
#endif

/**
 * @todo replace Rectangle with cropped Surface
 */
uint32_t DrawString(const Surface &out, std::string_view text, const Rectangle &rect, TextRenderOptions opts)
{
#ifdef __3DS__
	CtrTextScale scale = CtrTextScale::None;
	if (out.surface != nullptr && out.surface->w >= 640) {
		if (out.region.y >= 240 || (out.region.y + rect.position.y) >= 240) {
			scale = CtrTextScale::BottomScreen;
		} else {
			scale = CtrTextScale::TopScreen;
		}
	}
#else
	constexpr bool doubleWidth = false;
#endif
	const GameFontTables size = GetFontSizeFromUiFlags(opts.flags);
	const text_color color = GetColorFromFlags(opts.flags);

	int charactersInLine = 0;
	int lineWidth = 0;
	if (HasAnyOf(opts.flags, (UiFlags::AlignCenter | UiFlags::AlignRight | UiFlags::KerningFitSpacing))) {
#ifdef __3DS__
		lineWidth = GetLineWidth(text, size, opts.spacing, &charactersInLine, scale);
#else
		lineWidth = GetLineWidth(text, size, opts.spacing, &charactersInLine, doubleWidth);
#endif
	}

#ifdef __3DS__
	Point characterPosition { GetCtrLineStartX(opts.flags, rect, lineWidth, scale), rect.position.y };
#else
	Point characterPosition { GetLineStartX(opts.flags, rect, lineWidth), rect.position.y };
#endif
	const int initialX = characterPosition.x;

	const int rightMargin = rect.position.x + rect.size.width;
	const int bottomMargin = rect.size.height != 0 ? std::min(rect.position.y + rect.size.height + BaseLineOffset[size], out.h()) : out.h();

	if (opts.lineHeight == -1)
		opts.lineHeight = GetLineHeight(text, size);

	if (HasAnyOf(opts.flags, UiFlags::VerticalCenter)) {
		const int textHeight = static_cast<int>((c_count(text, '\n') + 1) * opts.lineHeight);
		characterPosition.y += std::max(0, (rect.size.height - textHeight) / 2);
	}

	characterPosition.y += BaseLineOffset[size];

	const bool outlined = HasAnyOf(opts.flags, UiFlags::Outlined);

	const Surface clippedOut = ClipSurface(out, rect);

	// Only draw the PentaCursor if the cursor is not at the end.
	if (HasAnyOf(opts.flags, UiFlags::PentaCursor) && static_cast<size_t>(opts.cursorPosition) == text.size()) {
		opts.cursorPosition = -1;
	}

	const uint32_t bytesDrawn = DoDrawString(clippedOut, text, rect, characterPosition,
	    lineWidth, charactersInLine, rightMargin, bottomMargin, size, color, outlined, opts,
#ifdef __3DS__
	    scale
#else
	    doubleWidth
#endif
	);

	if (HasAnyOf(opts.flags, UiFlags::PentaCursor)) {
		const ClxSprite sprite = (*pSPentSpn2Cels)[PentSpn2Spin()];
#ifdef __3DS__
		const int spriteW = ScaleCharWidth(sprite.width(), scale);
#else
		const int spriteW = doubleWidth ? sprite.width() * 2 : sprite.width();
#endif
		MaybeWrap(characterPosition, spriteW, rightMargin, initialX, opts.lineHeight);
#ifdef __3DS__
		if (scale != CtrTextScale::None) {
			static OwnedSurface spriteScratch(64, 64);
			if (spriteScratch.w() != sprite.width() || spriteScratch.h() != sprite.height()) {
				spriteScratch = OwnedSurface(sprite.width(), sprite.height());
			}
			SDL_FillSurfaceRect(spriteScratch.surface, nullptr, 0);
			RenderClxSprite(spriteScratch, sprite, { 0, 0 });
			clippedOut.ScaleBlitFromSkipColorIndexZero(spriteScratch, MakeSdlRect(0, 0, sprite.width(), sprite.height()),
			    MakeSdlRect(characterPosition.x, characterPosition.y + opts.lineHeight - BaseLineOffset[size], spriteW, sprite.height()));
		} else
#endif
		{
			ClxDraw(clippedOut, characterPosition + Displacement { 0, opts.lineHeight - BaseLineOffset[size] }, sprite);
		}
	}

	return bytesDrawn;
}

void DrawStringWithColors(const Surface &out, std::string_view fmt, DrawStringFormatArg *args, std::size_t argsLen, const Rectangle &rect, TextRenderOptions opts)
{
#ifdef __3DS__
	CtrTextScale scale = CtrTextScale::None;
	if (out.surface != nullptr && out.surface->w >= 640) {
		if (out.region.y >= 240 || (out.region.y + rect.position.y) >= 240) {
			scale = CtrTextScale::BottomScreen;
		} else {
			scale = CtrTextScale::TopScreen;
		}
	}
	const int effectiveBaseSpacing = opts.spacing;
#else
	constexpr bool doubleWidth = false;
	const int effectiveBaseSpacing = doubleWidth ? opts.spacing * 2 : opts.spacing;
#endif
	const GameFontTables size = GetFontSizeFromUiFlags(opts.flags);
	const text_color color = GetColorFromFlags(opts.flags);

	int charactersInLine = 0;
	int lineWidth = 0;
	if (HasAnyOf(opts.flags, (UiFlags::AlignCenter | UiFlags::AlignRight | UiFlags::KerningFitSpacing))) {
#ifdef __3DS__
		lineWidth = GetLineWidth(fmt, args, argsLen, 0, size, opts.spacing, &charactersInLine, std::nullopt, scale);
#else
		lineWidth = GetLineWidth(fmt, args, argsLen, 0, size, opts.spacing, &charactersInLine, std::nullopt, doubleWidth);
#endif
	}

#ifdef __3DS__
	Point characterPosition { GetCtrLineStartX(opts.flags, rect, lineWidth, scale), rect.position.y };
#else
	Point characterPosition { GetLineStartX(opts.flags, rect, lineWidth), rect.position.y };
#endif
	const int initialX = characterPosition.x;

	const int rightMargin = rect.position.x + rect.size.width;
	const int bottomMargin = rect.size.height != 0 ? std::min(rect.position.y + rect.size.height + BaseLineOffset[size], out.h()) : out.h();

	if (opts.lineHeight == -1)
		opts.lineHeight = GetLineHeight(fmt, args, argsLen, size);

	if (HasAnyOf(opts.flags, UiFlags::VerticalCenter)) {
		const int textHeight = static_cast<int>((CountNewlines(fmt, args, argsLen) + 1) * opts.lineHeight);
		characterPosition.y += std::max(0, (rect.size.height - textHeight) / 2);
	}

	characterPosition.y += BaseLineOffset[size];

	const bool outlined = HasAnyOf(opts.flags, UiFlags::Outlined);

	const Surface clippedOut = ClipSurface(out, rect);

	CurrentFont currentFont;
	int curSpacing = effectiveBaseSpacing;
	if (HasAnyOf(opts.flags, UiFlags::KerningFitSpacing)) {
#ifdef __3DS__
		curSpacing = AdjustCtrSpacingToFitHorizontally(effectiveBaseSpacing, charactersInLine, rect.size.width, lineWidth,
		    [&](int spacing) { return GetLineWidthWithScaledSpacing(fmt, args, argsLen, 0, size, spacing, nullptr, std::nullopt, scale); });
#else
		curSpacing = AdjustSpacingToFitHorizontally(lineWidth, effectiveBaseSpacing, charactersInLine, rect.size.width);
#endif
		if (curSpacing != effectiveBaseSpacing && HasAnyOf(opts.flags, UiFlags::AlignCenter | UiFlags::AlignRight)) {
#ifdef __3DS__
			const int adjustedLineWidth = GetLineWidthWithScaledSpacing(fmt, args, argsLen, 0, size, curSpacing, &charactersInLine, std::nullopt, scale);
#else
			const int adjustedLineWidth = GetLineWidth(fmt, args, argsLen, 0, size, curSpacing, &charactersInLine, std::nullopt, doubleWidth);
#endif
#ifdef __3DS__
			characterPosition.x = GetCtrLineStartX(opts.flags, rect, adjustedLineWidth, scale);
#else
			characterPosition.x = GetLineStartX(opts.flags, rect, adjustedLineWidth);
#endif
		}
	}

	char32_t prev = U'\0';
	char32_t next;
	std::string_view remaining = fmt;
	FmtArgParser fmtArgParser { fmt, args, argsLen };
	size_t cpLen;

	// The current formatted argument value being processed.
	std::string_view curFormatted;
	text_color curFormattedColor;

	// The string that we're currently processing: either `remaining` or `curFormatted`.
	std::string_view *str;

	for (; !(IsConsumed(curFormatted) && IsConsumed(remaining));
	     str->remove_prefix(cpLen), prev = next) {
		const bool isProcessingFormatArgValue = !IsConsumed(curFormatted);
		str = isProcessingFormatArgValue ? &curFormatted : &remaining;
		next = DecodeFirstUtf8CodePoint(*str, &cpLen);
		if (next == Utf8DecodeError) break;

		// {{ and }} escapes in fmt.
		if (!isProcessingFormatArgValue && (prev == U'{' || prev == U'}') && prev == next) continue;
		// ZWSP are line-breaking opportunities that can otherwise be skipped for rendering as they have 0-width.
		if (next == ZWSP) continue;

		if (!isProcessingFormatArgValue) {
			const std::optional<std::size_t> fmtArgPos = fmtArgParser(*str);
			if (fmtArgPos.has_value()) {
				// `fmtArgParser` has already consumed `*str`. Ensure the loop doesn't consume any more.
				cpLen = 0;
				// The loop assigns `prev = next`.
				// We reset it to U'\0' to ensure that {{ and }} escapes are not processed accross
				// the boundary of the format string and a formatted value.
				next = U'\0';
				currentFont.clear();
				const DrawStringFormatArg &arg = args[*fmtArgPos];
				curFormatted = arg.GetFormatted();
				curFormattedColor = GetColorFromFlags(arg.GetFlags());
				continue;
			}
		}

		const text_color curColor = isProcessingFormatArgValue ? curFormattedColor : color;
		if (!currentFont.load(size, curColor, next)) {
			next = U'?';
			if (!currentFont.load(size, curColor, next)) {
				app_fatal("Missing fonts");
			}
		}

		const uint8_t frame = next & 0xFF;
		const uint16_t glyphW = currentFont.glyph(frame).width();
#ifndef __3DS__
		const uint16_t width = doubleWidth ? glyphW * 2 : glyphW;
#endif
		bool shouldWrap = next == U'\n';
#ifdef __3DS__
		shouldWrap = shouldWrap || GlyphEndX(out, characterPosition.x, glyphW, scale) > rightMargin;
#else
		shouldWrap = shouldWrap || characterPosition.x + width > rightMargin;
#endif
		if (shouldWrap) {
			const int nextLineY = characterPosition.y + opts.lineHeight;
			if (nextLineY >= bottomMargin)
				break;
			characterPosition.y = nextLineY;

			if (HasAnyOf(opts.flags, UiFlags::KerningFitSpacing)) {
#ifdef __3DS__
				int nextLineWidth = isProcessingFormatArgValue
				    ? GetLineWidthWithScaledSpacing(remaining, args, argsLen, fmtArgParser.offset(), size, effectiveBaseSpacing, &charactersInLine,
				          /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - (curFormatted.size() - cpLen), scale)
				    : GetLineWidthWithScaledSpacing(remaining.substr(cpLen), args, argsLen, fmtArgParser.offset(), size, effectiveBaseSpacing, &charactersInLine, std::nullopt, scale);
#else
				int nextLineWidth = isProcessingFormatArgValue
				    ? GetLineWidth(remaining, args, argsLen, fmtArgParser.offset(), size, effectiveBaseSpacing, &charactersInLine,
				          /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - (curFormatted.size() - cpLen), doubleWidth)
				    : GetLineWidth(remaining.substr(cpLen), args, argsLen, fmtArgParser.offset(), size, effectiveBaseSpacing, &charactersInLine, std::nullopt, doubleWidth);
#endif
#ifdef __3DS__
				curSpacing = AdjustCtrSpacingToFitHorizontally(effectiveBaseSpacing, charactersInLine, rect.size.width, nextLineWidth,
				    [&](int spacing) {
					    return isProcessingFormatArgValue
					        ? GetLineWidthWithScaledSpacing(remaining, args, argsLen, fmtArgParser.offset(), size, spacing, nullptr,
					              /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - (curFormatted.size() - cpLen), scale)
					        : GetLineWidthWithScaledSpacing(remaining.substr(cpLen), args, argsLen, fmtArgParser.offset(), size, spacing, nullptr, std::nullopt, scale);
				    });
#else
				curSpacing = AdjustSpacingToFitHorizontally(nextLineWidth, effectiveBaseSpacing, charactersInLine, rect.size.width);
#endif
			}

			if (HasAnyOf(opts.flags, UiFlags::AlignCenter | UiFlags::AlignRight)) {
				// A newline belongs to the previous line; include only a wrapped glyph.
#ifdef __3DS__
				if (next == U'\n') {
					lineWidth = str->size() > cpLen
					    ? (isProcessingFormatArgValue
					            ? GetLineWidthWithScaledSpacing(remaining, args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine,
					                  /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - (curFormatted.size() - cpLen), scale)
					            : GetLineWidthWithScaledSpacing(remaining.substr(cpLen), args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine, std::nullopt, scale))
					    : 0;
				} else {
					lineWidth = isProcessingFormatArgValue
					    ? GetLineWidthWithScaledSpacing(remaining, args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine,
					          /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - curFormatted.size(), scale)
					    : GetLineWidthWithScaledSpacing(remaining, args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine, std::nullopt, scale);
				}
#else
				lineWidth = next == U'\n' ? 0 : width;
				if (str->size() > cpLen)
					lineWidth += (next == U'\n' ? 0 : curSpacing)
					    + (isProcessingFormatArgValue
					            ? GetLineWidth(remaining, args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine,
					                  /*firstArgOffset=*/args[fmtArgParser.offset() - 1].GetFormatted().size() - (curFormatted.size() - cpLen), doubleWidth)
					            : GetLineWidth(remaining.substr(cpLen), args, argsLen, fmtArgParser.offset(), size, curSpacing, &charactersInLine, std::nullopt, doubleWidth));
#endif
			}
#ifdef __3DS__
			characterPosition.x = GetCtrLineStartX(opts.flags, rect, lineWidth, scale);
#else
			characterPosition.x = GetLineStartX(opts.flags, rect, lineWidth);
#endif

			if (next == U'\n')
				continue;
		}

#ifdef __3DS__
		DrawFont(clippedOut, characterPosition, currentFont.glyph(frame), curColor, outlined, scale);
#else
		DrawFont(clippedOut, characterPosition, currentFont.glyph(frame), curColor, outlined, doubleWidth);
#endif
#ifdef __3DS__
		characterPosition.x = AdvanceTextX(out, characterPosition.x, glyphW, curSpacing, scale);
#else
		characterPosition.x += width + curSpacing;
#endif
	}

	if (HasAnyOf(opts.flags, UiFlags::PentaCursor)) {
		const ClxSprite sprite = (*pSPentSpn2Cels)[PentSpn2Spin()];
#ifdef __3DS__
		const int spriteW = ScaleCharWidth(sprite.width(), scale);
#else
		const int spriteW = doubleWidth ? sprite.width() * 2 : sprite.width();
#endif
		MaybeWrap(characterPosition, spriteW, rightMargin, initialX, opts.lineHeight);
#ifdef __3DS__
		if (scale != CtrTextScale::None) {
			static OwnedSurface spriteScratch(64, 64);
			if (spriteScratch.w() != sprite.width() || spriteScratch.h() != sprite.height()) {
				spriteScratch = OwnedSurface(sprite.width(), sprite.height());
			}
			SDL_FillSurfaceRect(spriteScratch.surface, nullptr, 0);
			RenderClxSprite(spriteScratch, sprite, { 0, 0 });
			clippedOut.ScaleBlitFromSkipColorIndexZero(spriteScratch, MakeSdlRect(0, 0, sprite.width(), sprite.height()),
			    MakeSdlRect(characterPosition.x, characterPosition.y + opts.lineHeight - BaseLineOffset[size], spriteW, sprite.height()));
		} else
#endif
		{
			ClxDraw(clippedOut, characterPosition + Displacement { 0, opts.lineHeight - BaseLineOffset[size] }, sprite);
		}
	}
}

uint8_t PentSpn2Spin()
{
	return GetAnimationFrame(8, 50);
}

bool IsBreakableWhitespace(char32_t c)
{
	return IsAnyOf(c, U' ', U'　', ZWSP);
}

} // namespace devilution

#pragma once
#include <cctype>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#define JSMN_STRICT
#define JSMN_STATIC
#define JSMN_PARENT_LINKS
#include <jsmn.h>

namespace devilution {

struct CtrReleaseAsset {
	std::string name;
	std::string url;
	uint64_t size = 0;
};

namespace detail {

inline bool ParseJsonTokens(std::string_view json, std::vector<jsmntok_t> &tokens, int &count)
{
	tokens.resize(128);
	for (;;) {
		jsmn_parser parser;
		jsmn_init(&parser);
		count = jsmn_parse(&parser, json.data(), json.size(), tokens.data(), tokens.size());
		if (count != JSMN_ERROR_NOMEM || tokens.size() >= 32768)
			break;
		tokens.resize(tokens.size() * 2);
	}
	if (count < 1 || tokens[0].type != JSMN_OBJECT || tokens[0].start < 0 || tokens[0].end < 0)
		return false;
	// A second JSON root must never be accepted as a valid API response.
	for (int i = 1; i < count; ++i)
		if (tokens[i].parent == -1)
			return false;
	return true;
}

inline std::optional<std::string> UnescapeJsonString(std::string_view json, const jsmntok_t &value)
{
	if (value.type != JSMN_STRING || value.start < 0 || value.end < value.start)
		return std::nullopt;
	std::string result;
	result.reserve(static_cast<size_t>(value.end - value.start));
	for (int p = value.start; p < value.end; ++p) {
		char c = json[p];
		if (c == '\\') {
			if (++p >= value.end)
				return std::nullopt;
			c = json[p];
			if (c != '/' && c != '"' && c != '\\')
				return std::nullopt;
		}
		result.push_back(c);
	}
	return result;
}

inline std::optional<uint64_t> ParsePositiveJsonUint(std::string_view json, const jsmntok_t &value)
{
	if (value.type != JSMN_PRIMITIVE || value.start < 0 || value.end <= value.start)
		return std::nullopt;
	uint64_t result = 0;
	for (int p = value.start; p < value.end; ++p) {
		const unsigned char c = static_cast<unsigned char>(json[p]);
		if (c < '0' || c > '9')
			return std::nullopt;
		const uint64_t digit = static_cast<uint64_t>(c - '0');
		if (result > (UINT64_MAX - digit) / 10)
			return std::nullopt;
		result = result * 10 + digit;
	}
	return result > 0 ? std::optional<uint64_t>(result) : std::nullopt;
}

inline bool EqualsInsensitive(std::string_view a, std::string_view b)
{
	if (a.size() != b.size())
		return false;
	for (size_t i = 0; i < a.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
			return false;
	}
	return true;
}

inline bool EndsWithInsensitive(std::string_view value, std::string_view suffix)
{
	if (value.size() < suffix.size())
		return false;
	return EqualsInsensitive(value.substr(value.size() - suffix.size()), suffix);
}

inline bool ValidHttpsAssetUrl(std::string_view url)
{
	if (url.size() <= 8 || url.substr(0, 8) != "https://")
		return false;
	for (unsigned char c : url) {
		if (c <= 0x20 || c == 0x7F)
			return false;
	}
	return true;
}

} // namespace detail

// Read a top-level string field, never a matching word in release notes/assets.
inline std::optional<std::string> CtrJsonString(std::string_view json, std::string_view key)
{
	std::vector<jsmntok_t> tokens;
	int count = 0;
	if (!detail::ParseJsonTokens(json, tokens, count))
		return std::nullopt;
	for (int i = 1; i + 1 < count; ++i) {
		const auto &t = tokens[i];
		if (t.type != JSMN_STRING || t.parent != 0 || json.substr(t.start, t.end - t.start) != key)
			continue;
		const auto &value = tokens[i + 1];
		if (value.parent != i)
			return std::nullopt;
		return detail::UnescapeJsonString(json, value);
	}
	return std::nullopt;
}

inline std::optional<CtrReleaseAsset> CtrJsonReleaseAsset(std::string_view json, std::string_view extension)
{
	constexpr uint64_t MaxAssetBytes = 64ULL * 1024 * 1024;
	std::vector<jsmntok_t> tokens;
	int count = 0;
	if (!detail::ParseJsonTokens(json, tokens, count))
		return std::nullopt;

	int assetsArrayIdx = -1;
	for (int i = 1; i + 1 < count; ++i) {
		const auto &t = tokens[i];
		if (t.type != JSMN_STRING || t.parent != 0 || json.substr(t.start, t.end - t.start) != "assets")
			continue;
		if (tokens[i + 1].type == JSMN_ARRAY && tokens[i + 1].parent == i)
			assetsArrayIdx = i + 1;
		break;
	}
	if (assetsArrayIdx < 0)
		return std::nullopt;

	const std::string preferredName = std::string("devil-3ds") + std::string(extension);
	std::optional<CtrReleaseAsset> fallback;

	for (int idx = assetsArrayIdx + 1; idx < count; ++idx) {
		if (tokens[idx].parent != assetsArrayIdx)
			continue;
		if (tokens[idx].type != JSMN_OBJECT)
			continue;

		std::optional<std::string> name;
		std::optional<std::string> url;
		std::optional<uint64_t> size;

		for (int k = idx + 1; k + 1 < count; ++k) {
			const auto &keyTok = tokens[k];
			if (keyTok.start >= tokens[idx].end)
				break;
			if (keyTok.type != JSMN_STRING || keyTok.parent != idx)
				continue;
			const auto &valTok = tokens[k + 1];
			if (valTok.parent != k)
				continue;
			const std::string_view key = json.substr(keyTok.start, keyTok.end - keyTok.start);
			if (key == "name") {
				name = detail::UnescapeJsonString(json, valTok);
			} else if (key == "browser_download_url") {
				url = detail::UnescapeJsonString(json, valTok);
			} else if (key == "size") {
				size = detail::ParsePositiveJsonUint(json, valTok);
			}
		}

		if (!name || !url || !size || *size > MaxAssetBytes || !detail::ValidHttpsAssetUrl(*url))
			continue;
		if (!detail::EndsWithInsensitive(*name, extension))
			continue;

		CtrReleaseAsset asset { std::move(*name), std::move(*url), *size };
		if (detail::EqualsInsensitive(asset.name, preferredName))
			return asset;
		if (!fallback)
			fallback = std::move(asset);
	}
	return fallback;
}

inline bool CtrValidReleaseTag(std::string_view tag)
{
	if (tag.empty() || tag.size() > 100) return false;
	for (unsigned char c : tag)
		if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != '-' && c != '_' && c != '.') return false;
	return true;
}
} // namespace devilution

#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
namespace devilution {
enum class CtrUpdateState {
	Available,
	Current,
	Different,
	Error,
	Installed,
	DownloadedForFbi,
	Cancelled,
};
struct CtrUpdateResult {
	CtrUpdateState state;
	std::string version;
	std::string detail;
	std::string assetUrl;
	uint64_t assetSize = 0;
	bool isHomebrew = false;
	bool canAutoRelaunch = false;
};
struct CtrUpdateProgress {
	bool downloading = false;
	bool installing = false;
	uint64_t doneBytes = 0;
	uint64_t totalBytes = 0;
};
inline constexpr std::string_view CtrProjectUrl = "github.com/Karolynaz/devil-3ds";
void CtrSetExecutablePath(const char *argv0);
void CtrCheckForUpdates();
void CtrStartUpdateInstall(std::string version, std::string assetUrl, uint64_t expectedSize);
void CtrCancelUpdate();
CtrUpdateProgress CtrGetUpdateProgress();
void CtrStopUpdateCheck();
bool CtrUpdateBusy();
std::optional<CtrUpdateResult> CtrPollUpdate();
void CtrRelaunchSelf();
std::string_view CtrBuildCommit();
std::string_view CtrPortVersion();
} // namespace devilution

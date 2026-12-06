#include "platform/ctr/update.hpp"
#include "platform/ctr/update_json.hpp"
#include "platform/ctr/sockets.hpp"
#include "platform/ctr/system.h"
#include <3ds.h>
#include <curl/curl.h>
#include <mbedtls/debug.h>
#include <mbedtls/ssl.h>
#include <sys/stat.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "game_mode.hpp"
#include "utils/paths.h"

#ifndef CTR_UPDATE_SD_PREFIX
#define CTR_UPDATE_SD_PREFIX "sdmc:"
#endif

namespace devilution {
namespace {
constexpr u64 CtrTitleId = 0x000400000D3D5000ULL;
constexpr uint64_t MaxAssetBytes = 64ULL * 1024 * 1024;
constexpr size_t IoChunkBytes = 64 * 1024;

std::atomic_bool Ready { false };
std::atomic_bool Stopping { false };
std::atomic_bool CancelRequested { false };
std::atomic_bool Downloading { false };
std::atomic_bool Installing { false };
std::atomic<uint64_t> ProgressDone { 0 };
std::atomic<uint64_t> ProgressTotal { 0 };

Thread Worker = nullptr;
CtrUpdateResult Result { CtrUpdateState::Error, {}, {}, {}, 0, false, false };
std::string ExecutablePath;
std::string PendingVersion;
std::string PendingUrl;
uint64_t PendingSize = 0;
constexpr size_t MaxResponse = 512 * 1024;

bool ShouldAbort()
{
	return Stopping.load(std::memory_order_relaxed) || CancelRequested.load(std::memory_order_relaxed);
}

bool EndsWithInsensitive(std::string_view value, std::string_view suffix)
{
	if (value.size() < suffix.size())
		return false;
	const std::string_view tail = value.substr(value.size() - suffix.size());
	for (size_t i = 0; i < suffix.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(tail[i])) != std::tolower(static_cast<unsigned char>(suffix[i])))
			return false;
	}
	return true;
}

bool FileExists(const std::string &path)
{
	struct stat st {};
	return ::stat(path.c_str(), &st) == 0;
}

void EnsureDirectoryExists(const std::string &dirPath)
{
	if (dirPath.empty())
		return;
	std::string current;
	current.reserve(dirPath.size());
	for (size_t i = 0; i < dirPath.size(); ++i) {
		const char ch = dirPath[i];
		current.push_back(ch);
		if (ch != '/' && i + 1 != dirPath.size())
			continue;
		if (current.size() <= 1 || current == "sdmc:" || current == "sdmc:/")
			continue;
		std::string trimmed = current;
		while (trimmed.size() > 1 && trimmed.back() == '/')
			trimmed.pop_back();
		if (trimmed == "sdmc:")
			continue;
		::mkdir(trimmed.c_str(), 0777);
	}
}

void EnsureParentDirectoryExists(const std::string &filePath)
{
	const size_t slash = filePath.find_last_of('/');
	if (slash != std::string::npos)
		EnsureDirectoryExists(filePath.substr(0, slash));
}

std::string Resolve3dsxTargetPath()
{
	if (!ExecutablePath.empty())
		return ExecutablePath;
	const std::string primaryPath = std::string(CTR_UPDATE_SD_PREFIX) + "/3ds/devil3ds/devil-3ds.3dsx";
	if (FileExists(primaryPath))
		return primaryPath;
	const std::string legacyPath = std::string(CTR_UPDATE_SD_PREFIX) + "/3ds/devilutionx/devil-3ds.3dsx";
	if (FileExists(legacyPath))
		return legacyPath;
	const std::string namedDirPath = std::string(CTR_UPDATE_SD_PREFIX) + "/3ds/devil-3ds/devil-3ds.3dsx";
	if (FileExists(namedDirPath))
		return namedDirPath;
	return primaryPath;
}

struct FileWriteState {
	std::FILE *file = nullptr;
	uint64_t written = 0;
	bool failed = false;
};

struct TlsTrace {
	std::unique_ptr<FILE, decltype(&std::fclose)> log { std::fopen((paths::ConfigPath() + "network-update.log").c_str(), "wb"), std::fclose };
	int state = -1;
	char curve[32] {};
	char errorBuffer[CURL_ERROR_SIZE] {};
	struct Event { int state; u64 tick; } events[32] {};
	size_t eventCount = 0;
	u64 started = 0;
	u64 sent = 0, received = 0;
	int lastSend = 0, lastReceive = 0;
};

// Keep only negotiation metadata, never raw packets or key material.
void TlsDebug(void *user, int, const char *, int, const char *message)
{
	auto &trace = *static_cast<TlsTrace *>(user);
	if (std::strncmp(message, "client state: ", 14) == 0) {
		const int state = std::atoi(message + 14);
		if (state != trace.state && trace.eventCount < 32)
			trace.events[trace.eventCount++] = { state, svcGetSystemTick() };
		trace.state = state;
	} else if (std::strncmp(message, "ECDH curve: ", 12) == 0) {
		std::snprintf(trace.curve, sizeof(trace.curve), "%s", message + 12);
		trace.curve[std::strcspn(trace.curve, "\r\n")] = '\0';
	} else {
		constexpr char SendPrefix[] = "ssl->f_send() returned ";
		constexpr char ReceivePrefix[] = "ssl->f_recv(_timeout)() returned ";
		if (std::strncmp(message, SendPrefix, sizeof(SendPrefix) - 1) == 0) {
			trace.lastSend = std::atoi(message + sizeof(SendPrefix) - 1);
			if (trace.lastSend > 0) trace.sent += trace.lastSend;
		} else if (std::strncmp(message, ReceivePrefix, sizeof(ReceivePrefix) - 1) == 0) {
			trace.lastReceive = std::atoi(message + sizeof(ReceivePrefix) - 1);
			if (trace.lastReceive > 0) trace.received += trace.lastReceive;
		}
	}
}

CURLcode ConfigureTls(CURL *, void *context, void *user)
{
	// Mbed TLS's default advertises its largest curves first. Prefer the
	// efficient modern groups on ARM11; retain larger certificate curves.
	static constexpr mbedtls_ecp_group_id curves[] = {
#if defined(MBEDTLS_ECP_DP_CURVE25519_ENABLED)
		MBEDTLS_ECP_DP_CURVE25519,
#endif
#if defined(MBEDTLS_ECP_DP_SECP256R1_ENABLED)
		MBEDTLS_ECP_DP_SECP256R1,
#endif
#if defined(MBEDTLS_ECP_DP_SECP384R1_ENABLED)
		MBEDTLS_ECP_DP_SECP384R1,
#endif
#if defined(MBEDTLS_ECP_DP_SECP521R1_ENABLED)
		MBEDTLS_ECP_DP_SECP521R1,
#endif
		MBEDTLS_ECP_DP_NONE,
	};
	auto *config = static_cast<mbedtls_ssl_config *>(context);
	mbedtls_ssl_conf_curves(config, curves);
#if defined(MBEDTLS_DEBUG_C) && !defined(NDEBUG)
	mbedtls_debug_set_threshold(2);
	mbedtls_ssl_conf_dbg(config, TlsDebug, user);
#else
	(void)user;
#endif
	return CURLE_OK;
}

size_t Receive(char *data, size_t size, size_t count, void *user)
{
	auto &response = *static_cast<std::string *>(user);
	if (response.size() > MaxResponse || (size != 0 && count > (MaxResponse - response.size()) / size)) return 0;
#ifdef __cpp_exceptions
	try {
#endif
		response.append(data, size * count);
#ifdef __cpp_exceptions
	} catch (const std::bad_alloc &) {
		// Exceptions must not cross libcurl's C callback boundary.
		return 0;
	}
#endif
	return size * count;
}

size_t WriteFileChunk(char *data, size_t size, size_t count, void *user)
{
	auto &state = *static_cast<FileWriteState *>(user);
	const size_t bytes = size * count;
	if (!state.file || bytes == 0)
		return bytes;
	if (state.written > MaxAssetBytes || bytes > MaxAssetBytes - state.written) {
		state.failed = true;
		return 0;
	}
	if (std::fwrite(data, 1, bytes, state.file) != bytes) {
		state.failed = true;
		return 0;
	}
	state.written += bytes;
	ProgressDone.store(state.written, std::memory_order_relaxed);
	return bytes;
}

int Progress(void *, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	return ShouldAbort() ? 1 : 0;
}

int DownloadProgress(void *, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t)
{
	if (dlnow > 0)
		ProgressDone.store(static_cast<uint64_t>(dlnow), std::memory_order_relaxed);
	if (dltotal > 0)
		ProgressTotal.store(static_cast<uint64_t>(dltotal), std::memory_order_relaxed);
	return ShouldAbort() ? 1 : 0;
}

bool DownloadAssetFile(CURL *curl, TlsTrace &trace, std::string_view url, const std::string &destPath,
    uint64_t &writtenBytes, std::string &error)
{
	if (!curl) {
		error = "HTTP initialization failed.";
		return false;
	}
	EnsureParentDirectoryExists(destPath);
	std::FILE *fp = std::fopen(destPath.c_str(), "wb");
	if (!fp) {
		error = "Could not create update file on SD card.";
		return false;
	}
	std::vector<char> fileBuf(IoChunkBytes);
	std::setvbuf(fp, fileBuf.data(), _IOFBF, fileBuf.size());

	FileWriteState state { fp, 0, false };
	trace.state = -1;
	trace.eventCount = 0;
	trace.started = svcGetSystemTick();
	trace.sent = trace.received = 0;
	trace.lastSend = trace.lastReceive = 0;
	trace.curve[0] = '\0';
	char *errorBuffer = trace.errorBuffer;
	errorBuffer[0] = '\0';
	const std::string address { url };

	CURLcode setup = CURLE_OK;
	auto set = [&](CURLoption option, auto value) {
		if (setup == CURLE_OK) setup = curl_easy_setopt(curl, option, value);
	};
	set(CURLOPT_URL, address.c_str());
	set(CURLOPT_USERAGENT, "devil-3ds/" CTR_PORT_VERSION);
	set(CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
	set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2 | CURL_SSLVERSION_MAX_TLSv1_2));
	set(CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
	set(CURLOPT_CAINFO, "romfs:/cacert.pem");
	set(CURLOPT_SSL_VERIFYPEER, 1L);
	set(CURLOPT_SSL_VERIFYHOST, 2L);
	set(CURLOPT_SSL_CTX_FUNCTION, ConfigureTls);
	set(CURLOPT_SSL_CTX_DATA, &trace);
	set(CURLOPT_FOLLOWLOCATION, 1L);
	set(CURLOPT_MAXREDIRS, 5L);
	set(CURLOPT_PROTOCOLS_STR, "https");
	set(CURLOPT_REDIR_PROTOCOLS_STR, "https");
	set(CURLOPT_CONNECTTIMEOUT, 30L);
	set(CURLOPT_LOW_SPEED_LIMIT, 1024L);
	set(CURLOPT_LOW_SPEED_TIME, 30L);
	set(CURLOPT_TIMEOUT, 600L);
	set(CURLOPT_NOSIGNAL, 1L);
	set(CURLOPT_NOPROGRESS, 0L);
	set(CURLOPT_XFERINFOFUNCTION, DownloadProgress);
	set(CURLOPT_ERRORBUFFER, errorBuffer);
	set(CURLOPT_WRITEFUNCTION, WriteFileChunk);
	set(CURLOPT_WRITEDATA, &state);
	if (setup != CURLE_OK) {
		std::fclose(fp);
		std::remove(destPath.c_str());
		error = std::string("HTTP setup failed: ") + curl_easy_strerror(setup);
		return false;
	}

	const CURLcode code = curl_easy_perform(curl);
	const bool flushOk = std::fflush(fp) == 0 && !std::ferror(fp);
	const bool closeOk = std::fclose(fp) == 0;
	writtenBytes = state.written;

	long status = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	double connected = 0, secured = 0, elapsed = 0;
	curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connected);
	curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME, &secured);
	curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &elapsed);
	if (trace.log) {
		std::fprintf(trace.log.get(), "Download %s\nHTTP %ld; curl %d; TCP %.3fs; TLS %.3fs; total %.3fs; bytes %llu\n%s\n",
		    address.c_str(), status, static_cast<int>(code), connected, secured, elapsed,
		    static_cast<unsigned long long>(writtenBytes),
		    errorBuffer[0] ? errorBuffer : curl_easy_strerror(code));
		std::fflush(trace.log.get());
	}

	if (ShouldAbort()) {
		std::remove(destPath.c_str());
		return false;
	}
	if (!flushOk || !closeOk || state.failed) {
		std::remove(destPath.c_str());
		error = "Failed writing update file to SD card.";
		return false;
	}
	if (code != CURLE_OK) {
		std::remove(destPath.c_str());
		error = code == CURLE_OPERATION_TIMEDOUT ? "Download timed out." : (errorBuffer[0] ? errorBuffer : curl_easy_strerror(code));
		return false;
	}
	if (status != 200) {
		std::remove(destPath.c_str());
		error = "Download HTTP error: " + std::to_string(status);
		return false;
	}
	return true;
}

bool Get(CURL *curl, TlsTrace &trace, std::string_view url, std::string &body, std::string &error)
{
	if (!curl) { error = "HTTP initialization failed."; return false; }
	trace.state = -1;
	trace.eventCount = 0;
	trace.started = svcGetSystemTick();
	trace.sent = trace.received = 0;
	trace.lastSend = trace.lastReceive = 0;
	trace.curve[0] = '\0';
	char *errorBuffer = trace.errorBuffer;
	errorBuffer[0] = '\0';
	const std::string address { url };
	CURLcode setup = CURLE_OK;
	auto set = [&](CURLoption option, auto value) {
		if (setup == CURLE_OK) setup = curl_easy_setopt(curl, option, value);
	};
	set(CURLOPT_URL, address.c_str());
	set(CURLOPT_USERAGENT, "devil-3ds/" CTR_PORT_VERSION);
	// SOC is IPv4-only; portlibs supports TLS 1.2 and HTTP/1.1.
	set(CURLOPT_IPRESOLVE, static_cast<long>(CURL_IPRESOLVE_V4));
	set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2 | CURL_SSLVERSION_MAX_TLSv1_2));
	set(CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
	set(CURLOPT_CAINFO, "romfs:/cacert.pem");
	set(CURLOPT_SSL_VERIFYPEER, 1L);
	set(CURLOPT_SSL_VERIFYHOST, 2L);
	set(CURLOPT_SSL_CTX_FUNCTION, ConfigureTls);
	set(CURLOPT_SSL_CTX_DATA, &trace);
	set(CURLOPT_PROTOCOLS_STR, "https");
	set(CURLOPT_CONNECTTIMEOUT, 30L);
	set(CURLOPT_TIMEOUT, 60L);
	set(CURLOPT_NOSIGNAL, 1L);
	set(CURLOPT_NOPROGRESS, 0L);
	set(CURLOPT_XFERINFOFUNCTION, Progress);
	set(CURLOPT_ERRORBUFFER, errorBuffer);
	set(CURLOPT_WRITEFUNCTION, Receive);
	set(CURLOPT_WRITEDATA, &body);
	if (setup != CURLE_OK) {
		error = std::string("HTTP setup failed: ") + curl_easy_strerror(setup);
		return false;
	}
	const CURLcode code = curl_easy_perform(curl);
	long status = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	double connected = 0, secured = 0, elapsed = 0;
	curl_easy_getinfo(curl, CURLINFO_CONNECT_TIME, &connected);
	curl_easy_getinfo(curl, CURLINFO_APPCONNECT_TIME, &secured);
	curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &elapsed);
	if (trace.log) {
		std::fprintf(trace.log.get(), "Version %s; URL %s\nHTTP %ld; curl %d; TCP %.3fs; TLS %.3fs; total %.3fs; TLS state %d; curve %s\n%s\n",
		    CTR_PORT_VERSION, address.c_str(), status, static_cast<int>(code), connected, secured, elapsed, trace.state, trace.curve,
		    errorBuffer[0] ? errorBuffer : curl_easy_strerror(code));
		for (size_t i = 0; i < trace.eventCount; ++i)
			std::fprintf(trace.log.get(), "TLS phase %d at %.3fs\n", trace.events[i].state,
			    static_cast<double>(trace.events[i].tick - trace.started) / SYSCLOCK_ARM11);
		std::fprintf(trace.log.get(), "TLS bytes sent %llu; received %llu; last send %d; last receive %d\n",
		    static_cast<unsigned long long>(trace.sent), static_cast<unsigned long long>(trace.received), trace.lastSend, trace.lastReceive);
		std::fflush(trace.log.get());
	}
	if (code != CURLE_OK) {
		if (code == CURLE_OPERATION_TIMEDOUT) {
			error = secured > 0 ? "GitHub response timed out."
			    : connected > 0 ? "TLS handshake timed out. Wi-Fi connected, but GitHub HTTPS did not complete."
			                    : "GitHub connection timed out. Check DNS or try another network.";
		} else {
			error = errorBuffer[0] ? errorBuffer : curl_easy_strerror(code);
		}
		return false;
	}
	if (status != 200) {
		const bool limited = status == 429 || (status == 403 && body.find("rate limit") != std::string::npos);
		error = limited ? "GitHub rate limit. Try again later." : "GitHub HTTP error: " + std::to_string(status);
		return false;
	}
	return true;
}

void Check(void *)
{
	const bool homebrew = envIsHomebrew();
	CtrUpdateResult result { CtrUpdateState::Error, {}, {}, {}, 0, homebrew, false };
	const bool socWasInitialized = n3ds_socIsInitialized();
#ifdef __cpp_exceptions
	try {
#endif
		if (!n3ds_socInit([]() { return ShouldAbort(); })) {
			result.detail = n3ds_networkError();
		} else {
			// The portlibs mbedTLS entropy source calls sslcGenerateRandomData.
			// It requires ssl:C to be initialized before TLS seeding.
			struct SslService {
				::Result status = sslcInit(0);
				~SslService() { if (R_SUCCEEDED(status)) sslcExit(); }
			} ssl;
			unsigned char randomProbe[32];
			const auto secureStatus = R_FAILED(ssl.status) ? ssl.status : sslcGenerateRandomData(randomProbe, sizeof(randomProbe));
			if (R_FAILED(secureStatus)) {
				char detail[100];
				std::snprintf(detail, sizeof(detail), "ssl:C %s failed (0x%08lX).",
				    R_FAILED(ssl.status) ? "initialization" : "random generation",
				    static_cast<unsigned long>(static_cast<uint32_t>(secureStatus)));
				result.detail = detail;
			} else if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
				result.detail = "HTTP initialization failed.";
			} else {
				struct CurlGlobalCleanup {
					~CurlGlobalCleanup() { curl_global_cleanup(); }
				} cleanup;
				TlsTrace trace;
				// Both requests use the same server. Reuse its connection/session
				// instead of parsing every CA and negotiating TLS a second time.
				std::string body;
				const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
				if (Get(handle.get(), trace, "https://api.github.com/repos/Karolynaz/devil-3ds/releases/latest", body, result.detail)) {
					const auto tag = CtrJsonString(body, "tag_name");
					const auto asset = CtrJsonReleaseAsset(body, homebrew ? ".3dsx" : ".cia");
					if (!tag || !CtrValidReleaseTag(*tag)) {
						result.detail = "Invalid release response from GitHub.";
					} else {
						result.version = *tag;
						if (asset) {
							result.assetUrl = asset->url;
							result.assetSize = asset->size;
						}
						body.clear();
						const std::string url = std::string("https://api.github.com/repos/Karolynaz/devil-3ds/compare/") + CTR_BUILD_COMMIT + "..." + *tag + "?per_page=1";
						if (Get(handle.get(), trace, url, body, result.detail)) {
							const auto status = CtrJsonString(body, "status");
							if (status && *status == "ahead") result.state = CtrUpdateState::Available;
							else if (status && (*status == "identical" || *status == "behind")) result.state = CtrUpdateState::Current;
							else if (status && *status == "diverged") result.state = CtrUpdateState::Different;
							else result.detail = "Invalid version comparison from GitHub.";
						}
					}
				}
			}
		}
#ifdef __cpp_exceptions
	} catch (const std::bad_alloc &) {
		result.state = CtrUpdateState::Error;
		result.version.clear();
		result.detail = "Out of memory.";
	} catch (...) {
		result.state = CtrUpdateState::Error;
		result.version.clear();
		result.detail = "Check failed.";
	}
#endif
	if (!socWasInitialized && !gbIsMultiplayer)
		n3ds_socExit();
	if (ShouldAbort()) {
		result.state = CtrUpdateState::Cancelled;
		result.version.clear();
		result.assetUrl.clear();
		result.assetSize = 0;
		result.detail = "Update check cancelled.";
	}
	Downloading.store(false, std::memory_order_release);
	Installing.store(false, std::memory_order_release);
	Result = std::move(result);
	Ready.store(true, std::memory_order_release);
}

bool HasEnoughSdSpace(uint64_t requiredBytes)
{
	FS_Archive sdArchive = 0;
	if (R_FAILED(FSUSER_OpenArchive(&sdArchive, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""))))
		return true;
	u64 freeBytes = 0;
	const ::Result res = FSUSER_GetFreeBytes(&freeBytes, sdArchive);
	FSUSER_CloseArchive(sdArchive);
	return R_FAILED(res) || freeBytes >= requiredBytes;
}

bool ValidateAndInstallCia(const std::string &ciaPath, uint64_t expectedSize, bool &wrongTitle, bool &cancelled, std::string &detail)
{
	wrongTitle = false;
	cancelled = false;

	if (R_FAILED(amInit())) {
		detail = "AM service unavailable.";
		return false;
	}
	struct AmExitGuard {
		~AmExitGuard() { amExit(); }
	} amGuard;

	Handle fileHandle = 0;
	if (R_SUCCEEDED(FSUSER_OpenFileDirectly(&fileHandle, ARCHIVE_SDMC, fsMakePath(PATH_EMPTY, ""),
	        fsMakePath(PATH_ASCII, "/cias/devil-3ds.cia"), FS_OPEN_READ, 0))) {
		AM_TitleInfo titleInfo {};
		const ::Result infoRes = AM_GetCiaFileInfo(MEDIATYPE_SD, &titleInfo, fileHandle);
		FSFILE_Close(fileHandle);
		if (R_SUCCEEDED(infoRes) && titleInfo.titleID != CtrTitleId) {
			wrongTitle = true;
			detail = "Downloaded CIA has an unexpected Title ID.";
			return false;
		}
	}

	std::FILE *fp = std::fopen(ciaPath.c_str(), "rb");
	if (!fp) {
		detail = "Could not open downloaded CIA for installation.";
		return false;
	}
	std::vector<u8> chunkBuf(IoChunkBytes);

	Handle ciaHandle = 0;
	const ::Result startRes = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
	if (R_FAILED(startRes)) {
		std::fclose(fp);
		char buf[64];
		std::snprintf(buf, sizeof(buf), "AM_StartCiaInstall failed (0x%08lX).", static_cast<unsigned long>(static_cast<uint32_t>(startRes)));
		detail = buf;
		return false;
	}

	u64 offset = 0;
	while (offset < expectedSize) {
		if (ShouldAbort()) {
			AM_CancelCIAInstall(ciaHandle);
			std::fclose(fp);
			cancelled = true;
			return false;
		}
		const size_t toRead = static_cast<size_t>(std::min<uint64_t>(chunkBuf.size(), expectedSize - offset));
		if (std::fread(chunkBuf.data(), 1, toRead, fp) != toRead) {
			AM_CancelCIAInstall(ciaHandle);
			std::fclose(fp);
			detail = "Failed reading CIA from SD card.";
			return false;
		}
		u32 bytesWritten = 0;
		const ::Result writeRes = FSFILE_Write(ciaHandle, &bytesWritten, offset, chunkBuf.data(), static_cast<u32>(toRead), 0);
		if (R_FAILED(writeRes) || bytesWritten != toRead) {
			AM_CancelCIAInstall(ciaHandle);
			std::fclose(fp);
			char buf[64];
			std::snprintf(buf, sizeof(buf), "CIA write failed (0x%08lX).", static_cast<unsigned long>(static_cast<uint32_t>(writeRes)));
			detail = buf;
			return false;
		}
		offset += bytesWritten;
		ProgressDone.store(offset, std::memory_order_relaxed);
	}
	std::fclose(fp);

	const ::Result finishRes = AM_FinishCiaInstall(ciaHandle);
	if (R_FAILED(finishRes)) {
		AM_CancelCIAInstall(ciaHandle);
		char buf[64];
		std::snprintf(buf, sizeof(buf), "AM_FinishCiaInstall failed (0x%08lX).", static_cast<unsigned long>(static_cast<uint32_t>(finishRes)));
		detail = buf;
		return false;
	}
	return true;
}

void InstallWorker(void *)
{
	const bool homebrew = envIsHomebrew();
	CtrUpdateResult result { CtrUpdateState::Error, PendingVersion, {}, PendingUrl, PendingSize, homebrew, false };

#ifdef __cpp_exceptions
	try {
#endif
		if (PendingUrl.size() <= 8 || PendingUrl.substr(0, 8) != "https://"
		    || PendingSize == 0 || PendingSize > MaxAssetBytes) {
			result.detail = "Invalid update package metadata.";
		} else if (!HasEnoughSdSpace(homebrew ? (PendingSize + 4ULL * 1024 * 1024) : (PendingSize * 2 + 8ULL * 1024 * 1024))) {
			result.detail = "Not enough free space on SD card.";
		} else {
			const std::string finalPath = homebrew
			    ? Resolve3dsxTargetPath()
			    : (std::string(CTR_UPDATE_SD_PREFIX) + "/cias/devil-3ds.cia");
			const std::string tmpPath = finalPath + ".tmp";
			uint64_t writtenBytes = 0;
			bool downloadOk = false;

			{
				const bool socWasInitialized = n3ds_socIsInitialized();
				if (!n3ds_socInit([]() { return ShouldAbort(); })) {
					result.detail = n3ds_networkError();
				} else {
					struct SslService {
						::Result status = sslcInit(0);
						~SslService() { if (R_SUCCEEDED(status)) sslcExit(); }
					} ssl;
					unsigned char randomProbe[32];
					const auto secureStatus = R_FAILED(ssl.status) ? ssl.status : sslcGenerateRandomData(randomProbe, sizeof(randomProbe));
					if (R_FAILED(secureStatus)) {
						char detail[100];
						std::snprintf(detail, sizeof(detail), "ssl:C %s failed (0x%08lX).",
						    R_FAILED(ssl.status) ? "initialization" : "random generation",
						    static_cast<unsigned long>(static_cast<uint32_t>(secureStatus)));
						result.detail = detail;
					} else if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
						result.detail = "HTTP initialization failed.";
					} else {
						struct CurlGlobalCleanup {
							~CurlGlobalCleanup() { curl_global_cleanup(); }
						} cleanup;
						TlsTrace trace;
						const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
						downloadOk = DownloadAssetFile(handle.get(), trace, PendingUrl, tmpPath, writtenBytes, result.detail);
					}
				}
				if (!socWasInitialized && !gbIsMultiplayer)
					n3ds_socExit();
			}

			if (ShouldAbort()) {
				std::remove(tmpPath.c_str());
				result.state = CtrUpdateState::Cancelled;
				result.detail = "Update cancelled.";
			} else if (!downloadOk) {
				std::remove(tmpPath.c_str());
			} else if (writtenBytes != PendingSize) {
				std::remove(tmpPath.c_str());
				result.detail = "Downloaded file size mismatch.";
			} else {
				Downloading.store(false, std::memory_order_release);
				Installing.store(true, std::memory_order_release);
				ProgressDone.store(0, std::memory_order_relaxed);
				ProgressTotal.store(PendingSize, std::memory_order_relaxed);

				if (homebrew) {
					const std::string bakPath = finalPath + ".bak";
					std::remove(bakPath.c_str());
					const bool hadExisting = FileExists(finalPath);
					if (hadExisting && std::rename(finalPath.c_str(), bakPath.c_str()) != 0) {
						std::remove(tmpPath.c_str());
						result.detail = "Could not replace existing .3dsx file.";
					} else if (std::rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
						if (hadExisting)
							std::rename(bakPath.c_str(), finalPath.c_str());
						std::remove(tmpPath.c_str());
						result.detail = "Could not write new .3dsx file.";
					} else {
						std::remove(bakPath.c_str());
						result.state = CtrUpdateState::Installed;
						result.canAutoRelaunch = false;
						result.detail = finalPath;
					}
				} else {
					std::remove(finalPath.c_str());
					if (std::rename(tmpPath.c_str(), finalPath.c_str()) != 0) {
						std::remove(tmpPath.c_str());
						result.detail = "Could not save CIA to sdmc:/cias/devil-3ds.cia.";
					} else {
						bool wrongTitle = false;
						bool cancelled = false;
						std::string installDetail;
						if (ValidateAndInstallCia(finalPath, PendingSize, wrongTitle, cancelled, installDetail)) {
							std::remove(finalPath.c_str());
							result.state = CtrUpdateState::Installed;
							result.canAutoRelaunch = true;
						} else if (cancelled) {
							result.state = CtrUpdateState::Cancelled;
							result.detail = "Update cancelled.";
						} else if (wrongTitle) {
							std::remove(finalPath.c_str());
							result.state = CtrUpdateState::Error;
							result.detail = installDetail;
						} else {
							result.state = CtrUpdateState::DownloadedForFbi;
							result.detail = installDetail;
						}
					}
				}
			}
		}
#ifdef __cpp_exceptions
	} catch (const std::bad_alloc &) {
		result.state = CtrUpdateState::Error;
		result.detail = "Out of memory.";
	} catch (...) {
		result.state = CtrUpdateState::Error;
		result.detail = "Update failed.";
	}
#endif

	Downloading.store(false, std::memory_order_release);
	Installing.store(false, std::memory_order_release);
	Result = std::move(result);
	Ready.store(true, std::memory_order_release);
}

void Stop()
{
	if (!Worker) return;
	threadJoin(Worker, UINT64_MAX);
	threadFree(Worker);
	Worker = nullptr;
}
} // namespace

void CtrSetExecutablePath(const char *argv0)
{
	ExecutablePath.clear();
	if (!argv0 || argv0[0] == '\0')
		return;
	const std::string_view arg(argv0);
	if (!EndsWithInsensitive(arg, ".3dsx"))
		return;
	if (arg.size() >= 5 && arg.substr(0, 5) == "sdmc:")
		ExecutablePath = std::string(arg);
	else if (arg.front() == '/')
		ExecutablePath = std::string(CTR_UPDATE_SD_PREFIX) + std::string(arg);
	else
		ExecutablePath = std::string(CTR_UPDATE_SD_PREFIX) + "/" + std::string(arg);
}

std::string_view CtrBuildCommit() { return CTR_BUILD_COMMIT; }
std::string_view CtrPortVersion() { return CTR_PORT_VERSION; }
void CtrStopUpdateCheck()
{
	Stopping.store(true, std::memory_order_relaxed);
	Stop();
}

void CtrCancelUpdate()
{
	CancelRequested.store(true, std::memory_order_relaxed);
}

CtrUpdateProgress CtrGetUpdateProgress()
{
	return {
		Downloading.load(std::memory_order_acquire),
		Installing.load(std::memory_order_acquire),
		ProgressDone.load(std::memory_order_relaxed),
		ProgressTotal.load(std::memory_order_relaxed),
	};
}

bool CtrUpdateBusy() { return Worker && !Ready.load(std::memory_order_acquire); }

void CtrCheckForUpdates()
{
	if (Stopping.load(std::memory_order_relaxed) || CtrUpdateBusy()) return;
	Stop();
	Ready = false;
	CancelRequested.store(false, std::memory_order_relaxed);
	Downloading.store(false, std::memory_order_relaxed);
	Installing.store(false, std::memory_order_relaxed);
	ProgressDone.store(0, std::memory_order_relaxed);
	ProgressTotal.store(0, std::memory_order_relaxed);
	const int core = ctr_is_n3ds() ? 2 : 1;
	Worker = threadCreate(Check, nullptr, 256 * 1024, 0x38, core, false);
	if (!Worker)
		Worker = threadCreate(Check, nullptr, 256 * 1024, 0x38, -2, false);
	if (!Worker) {
		Result = { CtrUpdateState::Error, {}, "Not enough memory to start update check.", {}, 0, false, false };
		Ready.store(true, std::memory_order_release);
	}
}

void CtrStartUpdateInstall(std::string version, std::string assetUrl, uint64_t expectedSize)
{
	if (Stopping.load(std::memory_order_relaxed) || CtrUpdateBusy())
		return;
	Stop();
	Ready = false;
	CancelRequested.store(false, std::memory_order_relaxed);
	Downloading.store(true, std::memory_order_release);
	Installing.store(false, std::memory_order_release);
	ProgressDone.store(0, std::memory_order_relaxed);
	ProgressTotal.store(expectedSize, std::memory_order_relaxed);
	PendingVersion = std::move(version);
	PendingUrl = std::move(assetUrl);
	PendingSize = expectedSize;

	const int core = ctr_is_n3ds() ? 2 : 1;
	Worker = threadCreate(InstallWorker, nullptr, 256 * 1024, 0x38, core, false);
	if (!Worker)
		Worker = threadCreate(InstallWorker, nullptr, 256 * 1024, 0x38, -2, false);
	if (!Worker) {
		Downloading.store(false, std::memory_order_release);
		Result = { CtrUpdateState::Error, PendingVersion, "Not enough memory to start update download.", {}, 0, false, false };
		Ready.store(true, std::memory_order_release);
	}
}

void CtrRelaunchSelf()
{
	if (R_SUCCEEDED(APT_PrepareToDoApplicationJump(0, CtrTitleId, MEDIATYPE_SD))) {
		u8 param[0x300] {};
		u8 hmac[0x20] {};
		APT_DoApplicationJump(param, sizeof(param), hmac);
	}
	std::exit(0);
}

std::optional<CtrUpdateResult> CtrPollUpdate()
{
	if (!Ready.load(std::memory_order_acquire)) return std::nullopt;
	Stop();
	Ready = false;
	return Result;
}
} // namespace devilution

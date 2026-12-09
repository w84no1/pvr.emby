#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace emby {

enum class StreamMode {
  DirectManaged = 0,
  DirectUrlOrHls = 1
};

enum class TimeshiftMode {
  Off = 0,
  LocalDisk = 1,
  ServerBuffer = 2
};

struct EmbyConfig {
  std::string serverUrl;
  std::string username;
  std::string password;
  std::string deviceId = "kodi-pvr-emby-default";
  std::string deviceName = "Kodi";
  std::string clientVersion = "0.2.0";

  bool verifySsl = true;
  int connectTimeoutSec = 15;

  bool includeRadio = false;
  bool groupFavorites = true;
  bool groupTags = true;
  std::string favoritesGroupName = "Favorites";

  int epgDays = 3;
  int epgChunkHours = 24;

  StreamMode streamMode = StreamMode::DirectManaged;
  TimeshiftMode timeshiftMode = TimeshiftMode::LocalDisk;
  int timeshiftMaxMb = 1024;
  bool serverBufferUseInputstreamAdaptive = true;

  bool transcodingEnabled = false;
  std::string transcodeVideoCodec = "h264";
  std::string transcodeAudioCodec = "aac";
  int transcodeMaxBitrateMbps = 8;
  int transcodeMaxHeight = 0;

  int dvrRefreshIntervalSec = 60;
};

inline bool StartsWithCaseInsensitive(const std::string& value, const std::string& prefix) {
  if (value.size() < prefix.size()) {
    return false;
  }
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(value[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

inline bool EndsWithCaseInsensitive(const std::string& value, const std::string& suffix) {
  if (value.size() < suffix.size()) {
    return false;
  }
  const std::size_t offset = value.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(value[offset + i])) !=
        std::tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

/**
 * Trims surrounding whitespace and trailing slashes, and validates http(s):// scheme.
 * Returns empty string if the URL is empty or lacks an http:// or https:// scheme.
 */
inline std::string NormalizeBaseUrl(const std::string& rawUrl) {
  std::size_t start = 0;
  while (start < rawUrl.size() && std::isspace(static_cast<unsigned char>(rawUrl[start]))) {
    ++start;
  }
  std::size_t end = rawUrl.size();
  while (end > start && std::isspace(static_cast<unsigned char>(rawUrl[end - 1]))) {
    --end;
  }
  std::string trimmed = rawUrl.substr(start, end - start);
  while (!trimmed.empty() && trimmed.back() == '/') {
    trimmed.pop_back();
  }
  if (!StartsWithCaseInsensitive(trimmed, "http://") &&
      !StartsWithCaseInsensitive(trimmed, "https://")) {
    return {};
  }
  // Ensure lowercase scheme
  for (std::size_t i = 0; i < trimmed.find("://"); ++i) {
    trimmed[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(trimmed[i])));
  }
  // Must have non-empty authority after "://"
  const std::size_t schemeEnd = trimmed.find("://") + 3;
  if (schemeEnd >= trimmed.size()) {
    return {};
  }
  return trimmed;
}

/**
 * Appends an Emby REST API path (e.g. "/LiveTv/Channels") to a normalized base URL,
 * ensuring "/emby" is present without duplicating it if the user's reverse proxy
 * base URL already ends with "/emby".
 */
inline std::string BuildApiUrl(const std::string& normalizedBaseUrl, const std::string& path) {
  if (normalizedBaseUrl.empty()) {
    return {};
  }
  std::string cleanPath = path;
  if (cleanPath.empty() || cleanPath.front() != '/') {
    cleanPath = "/" + cleanPath;
  }
  if (EndsWithCaseInsensitive(normalizedBaseUrl, "/emby")) {
    if (StartsWithCaseInsensitive(cleanPath, "/emby/")) {
      return normalizedBaseUrl + cleanPath.substr(5);
    }
    return normalizedBaseUrl + cleanPath;
  }
  if (StartsWithCaseInsensitive(cleanPath, "/emby/")) {
    return normalizedBaseUrl + cleanPath;
  }
  return normalizedBaseUrl + "/emby" + cleanPath;
}

/**
 * Resolves a possibly relative Emby stream/image URL against normalizedBaseUrl.
 */
inline std::string ResolveUrl(const std::string& normalizedBaseUrl,
                              const std::string& maybeRelativeUrl) {
  if (maybeRelativeUrl.empty()) {
    return {};
  }
  if (StartsWithCaseInsensitive(maybeRelativeUrl, "http://") ||
      StartsWithCaseInsensitive(maybeRelativeUrl, "https://")) {
    return maybeRelativeUrl;
  }
  if (normalizedBaseUrl.empty()) {
    return maybeRelativeUrl;
  }
  std::string rel = maybeRelativeUrl;
  if (rel.front() != '/') {
    rel = "/" + rel;
  }
  if (EndsWithCaseInsensitive(normalizedBaseUrl, "/emby") &&
      StartsWithCaseInsensitive(rel, "/emby/")) {
    return normalizedBaseUrl + rel.substr(5);
  }
  // If relative starts with /emby/ or /Videos/ or /LiveTv/, attach to scheme://authority
  // unless normalizedBaseUrl has a custom reverse-proxy subpath.
  const std::size_t schemeEnd = normalizedBaseUrl.find("://");
  const std::size_t pathStart =
      (schemeEnd != std::string::npos) ? normalizedBaseUrl.find('/', schemeEnd + 3)
                                       : std::string::npos;
  if (pathStart != std::string::npos && !StartsWithCaseInsensitive(rel, "/emby/")) {
    // Base has a subpath (e.g. https://host/emby or https://host/media)
    return normalizedBaseUrl + rel;
  }
  if (pathStart != std::string::npos) {
    return normalizedBaseUrl.substr(0, pathStart) + rel;
  }
  return normalizedBaseUrl + rel;
}

/**
 * Extracts host (without scheme or path, stripping port if present) from a normalized URL.
 */
inline std::string ExtractHost(const std::string& normalizedBaseUrl) {
  const std::size_t schemeEnd = normalizedBaseUrl.find("://");
  if (schemeEnd == std::string::npos) {
    return {};
  }
  const std::size_t hostStart = schemeEnd + 3;
  const std::size_t pathStart = normalizedBaseUrl.find('/', hostStart);
  std::string authority = (pathStart == std::string::npos)
                              ? normalizedBaseUrl.substr(hostStart)
                              : normalizedBaseUrl.substr(hostStart, pathStart - hostStart);
  if (!authority.empty() && authority.front() == '[') {
    const std::size_t closeBracket = authority.find(']');
    if (closeBracket != std::string::npos) {
      return authority.substr(1, closeBracket - 1);
    }
  }
  const std::size_t colonPos = authority.rfind(':');
  if (colonPos != std::string::npos) {
    return authority.substr(0, colonPos);
  }
  return authority;
}

} // namespace emby

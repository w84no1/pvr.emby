#pragma once

#include <ctime>
#include <optional>
#include <string>

namespace emby {

/**
 * Parses an ISO-8601 timestamp (e.g. "2026-11-29T20:00:00.0000000Z" or with ±HH:MM offset)
 * into UTC time_t. Returns std::nullopt on malformed input.
 */
std::optional<std::time_t> ParseIso8601Utc(const std::string& iso);

/**
 * Formats a UTC time_t as "YYYY-MM-DDTHH:MM:SSZ".
 */
std::string FormatIso8601Utc(std::time_t t);

/**
 * Formats a UTC time_t as "YYYY-MM-DD".
 */
std::string FormatIsoDate(std::time_t t);

/**
 * RFC 3986 percent-encoding for URL query values.
 */
std::string UrlEncode(const std::string& value);

/**
 * Standard RFC 4648 Base64 encoding (used for Kodi VFS CURL postdata).
 */
std::string Base64Encode(const std::string& data);

} // namespace emby

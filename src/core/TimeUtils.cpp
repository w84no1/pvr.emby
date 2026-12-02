#include "core/TimeUtils.h"

#include <cctype>
#include <cstdint>
#include <cstdio>

namespace emby {

namespace {

bool ParseDigits(const std::string& s, std::size_t pos, std::size_t count, int& out) {
  if (pos + count > s.size()) {
    return false;
  }
  int val = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[pos + i]);
    if (!std::isdigit(c)) {
      return false;
    }
    val = val * 10 + (c - '0');
  }
  out = val;
  return true;
}

std::time_t TmToUtcTimeT(std::tm& tmVal) {
#ifdef _WIN32
  return _mkgmtime(&tmVal);
#else
  return timegm(&tmVal);
#endif
}

bool TimeTToUtcTm(std::time_t t, std::tm& outTm) {
#ifdef _WIN32
  return gmtime_s(&outTm, &t) == 0;
#else
  return gmtime_r(&t, &outTm) != nullptr;
#endif
}

} // namespace

std::optional<std::time_t> ParseIso8601Utc(const std::string& iso) {
  // Minimum format: YYYY-MM-DDTHH:MM:SS (19 chars)
  if (iso.size() < 19) {
    return std::nullopt;
  }
  if (iso[4] != '-' || iso[7] != '-' || (iso[10] != 'T' && iso[10] != 't') ||
      iso[13] != ':' || iso[16] != ':') {
    return std::nullopt;
  }

  int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
  if (!ParseDigits(iso, 0, 4, year) || !ParseDigits(iso, 5, 2, month) ||
      !ParseDigits(iso, 8, 2, day) || !ParseDigits(iso, 11, 2, hour) ||
      !ParseDigits(iso, 14, 2, minute) || !ParseDigits(iso, 17, 2, second)) {
    return std::nullopt;
  }

  if (month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 ||
      minute < 0 || minute > 59 || second < 0 || second > 60) {
    return std::nullopt;
  }

  std::size_t pos = 19;
  // Skip optional fractional seconds (.0000000)
  if (pos < iso.size() && iso[pos] == '.') {
    ++pos;
    const std::size_t fracStart = pos;
    while (pos < iso.size() && std::isdigit(static_cast<unsigned char>(iso[pos]))) {
      ++pos;
    }
    if (pos == fracStart) {
      return std::nullopt;
    }
  }

  int tzOffsetSec = 0;
  if (pos < iso.size()) {
    if (iso[pos] == 'Z' || iso[pos] == 'z') {
      ++pos;
    } else if (iso[pos] == '+' || iso[pos] == '-') {
      const int sign = (iso[pos] == '+') ? 1 : -1;
      ++pos;
      int tzHour = 0;
      int tzMin = 0;
      if (!ParseDigits(iso, pos, 2, tzHour)) {
        return std::nullopt;
      }
      pos += 2;
      if (pos < iso.size() && iso[pos] == ':') {
        ++pos;
      }
      if (pos < iso.size()) {
        if (!ParseDigits(iso, pos, 2, tzMin)) {
          return std::nullopt;
        }
        pos += 2;
      }
      if (tzHour > 23 || tzMin > 59) {
        return std::nullopt;
      }
      tzOffsetSec = sign * (tzHour * 3600 + tzMin * 60);
    } else {
      return std::nullopt;
    }
  }

  if (pos != iso.size()) {
    return std::nullopt;
  }

  std::tm tmVal{};
  tmVal.tm_year = year - 1900;
  tmVal.tm_mon = month - 1;
  tmVal.tm_mday = day;
  tmVal.tm_hour = hour;
  tmVal.tm_min = minute;
  tmVal.tm_sec = second;
  tmVal.tm_isdst = 0;

  const std::time_t raw = TmToUtcTimeT(tmVal);
  if (raw == static_cast<std::time_t>(-1)) {
    return std::nullopt;
  }
  return raw - tzOffsetSec;
}

std::string FormatIso8601Utc(std::time_t t) {
  std::tm tmVal{};
  if (!TimeTToUtcTm(t, tmVal)) {
    return {};
  }
  char buf[80]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                tmVal.tm_year + 1900, tmVal.tm_mon + 1, tmVal.tm_mday,
                tmVal.tm_hour, tmVal.tm_min, tmVal.tm_sec);
  return std::string(buf);
}

std::string FormatIsoDate(std::time_t t) {
  std::tm tmVal{};
  if (!TimeTToUtcTm(t, tmVal)) {
    return {};
  }
  char buf[48]{};
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d",
                tmVal.tm_year + 1900, tmVal.tm_mon + 1, tmVal.tm_mday);
  return std::string(buf);
}

std::string UrlEncode(const std::string& value) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(value.size() * 3);
  for (unsigned char c : value) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[(c >> 4) & 0x0F]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::string Base64Encode(const std::string& data) {
  static constexpr char kTable[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);

  std::size_t i = 0;
  while (i + 2 < data.size()) {
    const uint32_t triple = (static_cast<uint32_t>(static_cast<unsigned char>(data[i])) << 16) |
                            (static_cast<uint32_t>(static_cast<unsigned char>(data[i + 1])) << 8) |
                            static_cast<uint32_t>(static_cast<unsigned char>(data[i + 2]));
    out.push_back(kTable[(triple >> 18) & 0x3F]);
    out.push_back(kTable[(triple >> 12) & 0x3F]);
    out.push_back(kTable[(triple >> 6) & 0x3F]);
    out.push_back(kTable[triple & 0x3F]);
    i += 3;
  }

  const std::size_t rem = data.size() - i;
  if (rem == 1) {
    const uint32_t val = static_cast<uint32_t>(static_cast<unsigned char>(data[i])) << 16;
    out.push_back(kTable[(val >> 18) & 0x3F]);
    out.push_back(kTable[(val >> 12) & 0x3F]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    const uint32_t val = (static_cast<uint32_t>(static_cast<unsigned char>(data[i])) << 16) |
                         (static_cast<uint32_t>(static_cast<unsigned char>(data[i + 1])) << 8);
    out.push_back(kTable[(val >> 18) & 0x3F]);
    out.push_back(kTable[(val >> 12) & 0x3F]);
    out.push_back(kTable[(val >> 6) & 0x3F]);
    out.push_back('=');
  }

  return out;
}

} // namespace emby

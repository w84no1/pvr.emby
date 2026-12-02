#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace emby {

enum class LogLevel {
  Debug,
  Info,
  Warning,
  Error
};

/**
 * Scrubs sensitive credentials (api_key query parameters, X-Emby-Token headers,
 * AccessToken and Pw JSON fields) from log messages.
 */
inline std::string RedactSecrets(std::string text) {
  auto redactAfterMarker = [&text](const std::string& marker, bool caseInsensitive,
                                    const std::string& stopChars) {
    std::size_t pos = 0;
    while (pos < text.size()) {
      std::size_t found = std::string::npos;
      if (!caseInsensitive) {
        found = text.find(marker, pos);
      } else {
        auto it = std::search(
            text.begin() + static_cast<std::ptrdiff_t>(pos), text.end(),
            marker.begin(), marker.end(),
            [](char a, char b) {
              return std::tolower(static_cast<unsigned char>(a)) ==
                     std::tolower(static_cast<unsigned char>(b));
            });
        if (it != text.end()) {
          found = static_cast<std::size_t>(std::distance(text.begin(), it));
        }
      }

      if (found == std::string::npos) {
        break;
      }

      const std::size_t valStart = found + marker.size();
      std::size_t valEnd = valStart;
      while (valEnd < text.size() && stopChars.find(text[valEnd]) == std::string::npos) {
        ++valEnd;
      }
      if (valEnd > valStart) {
        text.replace(valStart, valEnd - valStart, "***");
        pos = valStart + 3;
      } else {
        pos = valStart;
      }
    }
  };

  redactAfterMarker("api_key=", true, "& \t\r\n\"'");
  redactAfterMarker("X-Emby-Token: ", true, "\r\n\"'");
  redactAfterMarker("X-Emby-Token=", true, "& \t\r\n\"'");
  redactAfterMarker("\"AccessToken\":\"", false, "\"");
  redactAfterMarker("\"AccessToken\": \"", false, "\"");
  redactAfterMarker("\"Pw\":\"", false, "\"");
  redactAfterMarker("\"Pw\": \"", false, "\"");

  return text;
}

class ILogger {
public:
  virtual ~ILogger() = default;
  virtual void Log(LogLevel level, const std::string& message) = 0;

  void Debug(const std::string& msg) { Log(LogLevel::Debug, msg); }
  void Info(const std::string& msg) { Log(LogLevel::Info, msg); }
  void Warning(const std::string& msg) { Log(LogLevel::Warning, msg); }
  void Error(const std::string& msg) { Log(LogLevel::Error, msg); }
};

class NullLogger : public ILogger {
public:
  void Log(LogLevel, const std::string&) override {}
};

} // namespace emby

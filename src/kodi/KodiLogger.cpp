#include "kodi/KodiLogger.h"

#include <kodi/AddonBase.h>

namespace emby {

void KodiLogger::Log(LogLevel level, const std::string& message) {
  ADDON_LOG kodiLevel = ADDON_LOG_INFO;
  switch (level) {
    case LogLevel::Debug:
      kodiLevel = ADDON_LOG_DEBUG;
      break;
    case LogLevel::Info:
      kodiLevel = ADDON_LOG_INFO;
      break;
    case LogLevel::Warning:
      kodiLevel = ADDON_LOG_WARNING;
      break;
    case LogLevel::Error:
      kodiLevel = ADDON_LOG_ERROR;
      break;
  }
  const std::string safeMessage = RedactSecrets(message);
  kodi::Log(kodiLevel, "[pvr.emby] %s", safeMessage.c_str());
}

} // namespace emby

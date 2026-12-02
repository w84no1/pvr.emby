#pragma once

#include "core/ILogger.h"

namespace emby {

class KodiLogger : public ILogger {
public:
  void Log(LogLevel level, const std::string& message) override;
};

} // namespace emby

#pragma once

#include "core/IHttpClient.h"
#include "core/ILogger.h"

namespace emby {

class KodiHttpClient : public IHttpClient {
public:
  explicit KodiHttpClient(ILogger& logger);
  HttpResponse Send(const HttpRequest& request) override;

private:
  ILogger& m_logger;
};

} // namespace emby

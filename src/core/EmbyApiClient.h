#pragma once

#include "core/EmbyAuth.h"
#include "core/EmbyConfig.h"
#include "core/EmbyModels.h"
#include "core/IHttpClient.h"
#include "core/ILogger.h"
#include "core/IdMapper.h"

#include <ctime>
#include <optional>
#include <string>
#include <vector>

namespace emby {

class EmbyApiClient {
public:
  EmbyApiClient(const EmbyConfig& config, EmbyAuth& auth, IHttpClient& http, ILogger& logger);

  std::optional<EmbyServerInfo> GetServerInfo();
  std::optional<EmbyLiveTvInfo> GetLiveTvInfo();

  bool GetChannels(bool includeRadio, IdMapper& idMapper, std::vector<EmbyChannel>& outChannels);

  bool GetPrograms(const std::vector<std::string>& channelEmbyIds,
                   std::time_t startUtc,
                   std::time_t endUtc,
                   const IdMapper& idMapper,
                   std::vector<EmbyProgram>& outPrograms);

  std::optional<EmbyPlaybackInfo> OpenLiveStream(const std::string& channelEmbyId, StreamMode mode);

  void ReportPlaybackStart(const EmbyPlaybackInfo& info);
  void ReportPlaybackProgress(const EmbyPlaybackInfo& info, bool isPaused = false);
  void ReportPlaybackStopped(const EmbyPlaybackInfo& info);
  void CloseLiveStream(const std::string& liveStreamId);

private:
  HttpResponse SendAuthenticated(const std::string& method,
                                 const std::string& apiPath,
                                 const std::string& jsonBody = {});

  std::string BuildItemImageUrl(const std::string& itemId,
                                const std::string& imageType,
                                const std::string& tag,
                                const std::string& accessToken) const;

  EmbyConfig m_config;
  EmbyAuth& m_auth;
  IHttpClient& m_http;
  ILogger& m_logger;
};

} // namespace emby

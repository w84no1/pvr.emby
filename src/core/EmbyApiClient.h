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
                   IdMapper& idMapper,
                   std::vector<EmbyProgram>& outPrograms);

  std::optional<EmbyPlaybackInfo> OpenLiveStream(const std::string& channelEmbyId, StreamMode mode);
  std::optional<EmbyPlaybackInfo> OpenRecordingPlayback(const std::string& recordingEmbyId,
                                                        bool isInProgress = false,
                                                        bool forceHls = false);

  void ReportPlaybackStart(const EmbyPlaybackInfo& info, int64_t positionTicks = 0);
  void ReportPlaybackProgress(const EmbyPlaybackInfo& info,
                              bool isPaused = false,
                              int64_t positionTicks = 0);
  void ReportPlaybackStopped(const EmbyPlaybackInfo& info, int64_t positionTicks = 0);
  void CloseLiveStream(const std::string& liveStreamId);
  void StopActiveEncoding(const std::string& playSessionId);

  bool GetRecordings(const IdMapper& idMapper, std::vector<EmbyRecording>& outRecordings);
  std::optional<EmbyRecording> GetRecording(const std::string& recordingId,
                                            const IdMapper& idMapper);
  bool DeleteRecording(const std::string& recordingId);
  bool SetRecordingPlayed(const std::string& recordingId, bool played);
  bool SetRecordingResumePosition(const std::string& recordingId, int positionSec);

  bool GetTimers(const IdMapper& idMapper, std::vector<EmbyTimer>& outTimers);
  bool GetSeriesTimers(const IdMapper& idMapper, std::vector<EmbySeriesTimer>& outSeriesTimers);
  bool AddOneShotTimer(const EmbyTimer& timer);
  bool UpdateOneShotTimer(const EmbyTimer& timer);
  bool DeleteOneShotTimer(const std::string& embyTimerId);
  bool AddSeriesTimer(const EmbySeriesTimer& rule);
  bool UpdateSeriesTimer(const EmbySeriesTimer& rule);
  bool DeleteSeriesTimer(const std::string& embySeriesTimerId);

private:
  HttpResponse SendAuthenticated(const std::string& method,
                                 const std::string& apiPath,
                                 const std::string& jsonBody = {});

  std::optional<EmbyPlaybackInfo> RequestPlaybackInfo(const std::string& itemId,
                                                      bool isLiveChannel,
                                                      bool autoOpenLiveStream,
                                                      bool wantHls,
                                                      bool isInProgressRecording);

  bool ParseRecordingItem(const void* jsonObjPtr,
                          const IdMapper& idMapper,
                          const std::string& token,
                          EmbyRecording& outRec) const;

  std::vector<std::string> DiscoverRecordingFolderIds(const std::string& userId);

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

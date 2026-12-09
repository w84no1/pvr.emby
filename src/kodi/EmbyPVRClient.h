#pragma once

#include "core/ChannelManager.h"
#include "core/DvrManager.h"
#include "core/EmbyApiClient.h"
#include "core/EmbyAuth.h"
#include "core/EmbyConfig.h"
#include "kodi/KodiHttpClient.h"
#include "kodi/KodiLogger.h"
#include "kodi/LiveStreamSession.h"
#include "kodi/RecordedStreamSession.h"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <kodi/addon-instance/PVR.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace emby {

class ATTR_DLL_LOCAL EmbyPVRClient : public kodi::addon::CInstancePVRClient {
public:
  explicit EmbyPVRClient(const kodi::addon::IInstanceInfo& instance);
  ~EmbyPVRClient() override;

  ADDON_STATUS SetInstanceSetting(const std::string& settingName,
                                  const kodi::addon::CSettingValue& settingValue) override;

  PVR_ERROR GetCapabilities(kodi::addon::PVRCapabilities& capabilities) override;
  PVR_ERROR GetBackendName(std::string& name) override;
  PVR_ERROR GetBackendVersion(std::string& version) override;
  PVR_ERROR GetConnectionString(std::string& connection) override;
  PVR_ERROR GetBackendHostname(std::string& hostname) override;

  PVR_ERROR GetChannelsAmount(int& amount) override;
  PVR_ERROR GetChannels(bool radio, kodi::addon::PVRChannelsResultSet& results) override;

  PVR_ERROR GetChannelGroupsAmount(int& amount) override;
  PVR_ERROR GetChannelGroups(bool radio, kodi::addon::PVRChannelGroupsResultSet& results) override;
  PVR_ERROR GetChannelGroupMembers(const kodi::addon::PVRChannelGroup& group,
                                   kodi::addon::PVRChannelGroupMembersResultSet& results) override;

  PVR_ERROR GetEPGForChannel(int channelUid,
                             time_t start,
                             time_t end,
                             kodi::addon::PVREPGTagsResultSet& results) override;

  PVR_ERROR GetRecordingsAmount(bool deleted, int& amount) override;
  PVR_ERROR GetRecordings(bool deleted, kodi::addon::PVRRecordingsResultSet& results) override;
  PVR_ERROR DeleteRecording(const kodi::addon::PVRRecording& recording) override;
  PVR_ERROR GetRecordingSize(const kodi::addon::PVRRecording& recording, int64_t& size) override;
  PVR_ERROR SetRecordingPlayCount(const kodi::addon::PVRRecording& recording, int count) override;
  PVR_ERROR SetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording,
                                           int lastplayedposition) override;
  PVR_ERROR GetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording,
                                           int& position) override;
  PVR_ERROR GetRecordingStreamProperties(
      const kodi::addon::PVRRecording& recording,
      std::vector<kodi::addon::PVRStreamProperty>& properties) override;

#ifdef KODI_PVR_PIERS
  bool OpenRecordedStream(const kodi::addon::PVRRecording& recording, int64_t& streamId) override;
  void CloseRecordedStream(int64_t streamId) override;
  int ReadRecordedStream(int64_t streamId, unsigned char* buffer, unsigned int size) override;
  int64_t SeekRecordedStream(int64_t streamId, int64_t position, int whence) override;
  int64_t LengthRecordedStream(int64_t streamId) override;
#else
  bool OpenRecordedStream(const kodi::addon::PVRRecording& recording) override;
  void CloseRecordedStream() override;
  int ReadRecordedStream(unsigned char* buffer, unsigned int size) override;
  int64_t SeekRecordedStream(int64_t position, int whence) override;
  int64_t LengthRecordedStream() override;
#endif

  PVR_ERROR GetTimerTypes(std::vector<kodi::addon::PVRTimerType>& types) override;
  PVR_ERROR GetTimersAmount(int& amount) override;
  PVR_ERROR GetTimers(kodi::addon::PVRTimersResultSet& results) override;
  PVR_ERROR AddTimer(const kodi::addon::PVRTimer& timer) override;
  PVR_ERROR DeleteTimer(const kodi::addon::PVRTimer& timer, bool forceDelete) override;
  PVR_ERROR UpdateTimer(const kodi::addon::PVRTimer& timer) override;

  bool OpenLiveStream(const kodi::addon::PVRChannel& channel) override;
  void CloseLiveStream() override;
  int ReadLiveStream(unsigned char* buffer, unsigned int size) override;
  int64_t SeekLiveStream(int64_t position, int whence) override;
  int64_t LengthLiveStream() override;
  bool CanPauseStream() override;
  bool CanSeekStream() override;
  void PauseStream(bool paused) override;
  bool IsRealTimeStream() override;
  PVR_ERROR GetStreamTimes(kodi::addon::PVRStreamTimes& times) override;
  PVR_ERROR GetStreamReadChunkSize(int& chunksize) override;

#ifdef KODI_PVR_PIERS
  PVR_ERROR GetChannelStreamProperties(
      const kodi::addon::PVRChannel& channel,
      PVR_SOURCE source,
      std::vector<kodi::addon::PVRStreamProperty>& properties) override;
#else
  PVR_ERROR GetChannelStreamProperties(
      const kodi::addon::PVRChannel& channel,
      std::vector<kodi::addon::PVRStreamProperty>& properties) override;
#endif

private:
  void LoadConfig(const kodi::addon::IInstanceInfo& instance);
  void ConnectionLoop();
  void ClosePendingUrlLiveStream();
  void ClosePendingUrlRecordingStream();
  bool IsInputStreamAdaptiveReady(std::string* outVersion = nullptr) const;
  void PopulateStreamProperties(const EmbyPlaybackInfo& info,
                                bool isRealtime,
                                bool playFromBeginning,
                                std::vector<kodi::addon::PVRStreamProperty>& properties);

  EmbyConfig m_config;
  std::filesystem::path m_timeshiftDir;
  KodiLogger m_logger;
  KodiHttpClient m_http;
  std::unique_ptr<EmbyAuth> m_auth;
  std::unique_ptr<EmbyApiClient> m_api;
  ChannelManager m_channels;
  DvrManager m_dvr;
  std::unique_ptr<LiveStreamSession> m_liveSession;
  std::unique_ptr<RecordedStreamSession> m_recordedSession;

  mutable std::mutex m_serverInfoMutex;
  EmbyServerInfo m_serverInfo;

  std::mutex m_urlStreamMutex;
  std::optional<EmbyPlaybackInfo> m_activeUrlStream;
  std::optional<EmbyPlaybackInfo> m_activeUrlRecording;

  std::atomic<int64_t> m_nextRecordedStreamId{1};
  std::atomic<int64_t> m_activeRecordedStreamId{0};
  std::atomic<bool> m_notifiedMissingIsa{false};

  std::mutex m_connMutex;
  std::condition_variable m_connCv;
  std::atomic<bool> m_stopRequested{false};
  std::thread m_connThread;
};

} // namespace emby

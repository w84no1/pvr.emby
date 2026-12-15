#include "kodi/EmbyPVRClient.h"

#include "core/IdMapper.h"
#include "core/TimeUtils.h"
#include "core/TimeshiftBuffer.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#ifdef __APPLE__
#include <TargetConditionals.h>
#endif
#include <kodi/General.h>

namespace emby {

namespace {

constexpr unsigned int kTimerTypeOneShotEpg = 1;
constexpr unsigned int kTimerTypeOneShotManual = 2;
constexpr unsigned int kTimerTypeSeriesEpg = 3;
constexpr unsigned int kTimerTypeSeriesManual = 4;

std::string PlatformDeviceName() {
#if defined(_WIN32)
  return "Kodi (Windows)";
#elif defined(__ANDROID__)
  return "Kodi (Android)";
#elif defined(__APPLE__)
#if defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
  return "Kodi (iOS)";
#else
  return "Kodi (macOS)";
#endif
#elif defined(__linux__)
  return "Kodi (Linux)";
#else
  return "Kodi";
#endif
}

std::string MakeStableDeviceId(const kodi::addon::IInstanceInfo& instance) {
  std::string raw = instance.GetID();
  if (raw.empty()) {
    raw = "instance-" + std::to_string(instance.GetNumber());
  }
  const uint32_t h = HashToUid("pvr.emby:" + raw);
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "kodi-pvr-emby-%08x", h);
  return std::string(buf);
}

PVR_TIMER_STATE MapTimerState(EmbyTimerStatus status) {
  switch (status) {
    case EmbyTimerStatus::New:
      return PVR_TIMER_STATE_SCHEDULED;
    case EmbyTimerStatus::InProgress:
      return PVR_TIMER_STATE_RECORDING;
    case EmbyTimerStatus::Completed:
      return PVR_TIMER_STATE_COMPLETED;
    case EmbyTimerStatus::Cancelled:
      return PVR_TIMER_STATE_CANCELLED;
    case EmbyTimerStatus::ConflictedOk:
      return PVR_TIMER_STATE_CONFLICT_OK;
    case EmbyTimerStatus::ConflictedNotOk:
      return PVR_TIMER_STATE_CONFLICT_NOK;
    case EmbyTimerStatus::Error:
      return PVR_TIMER_STATE_ERROR;
  }
  return PVR_TIMER_STATE_SCHEDULED;
}

} // namespace

EmbyPVRClient::EmbyPVRClient(const kodi::addon::IInstanceInfo& instance)
    : kodi::addon::CInstancePVRClient(instance), m_http(m_logger) {
  LoadConfig(instance);
  TimeshiftBuffer::CleanupStaleFiles(m_timeshiftDir);

  m_auth = std::make_unique<EmbyAuth>(m_config, m_http, m_logger);
  m_api = std::make_unique<EmbyApiClient>(m_config, *m_auth, m_http, m_logger);
  m_liveSession = std::make_unique<LiveStreamSession>(*m_api, m_logger);
  m_recordedSession =
      std::make_unique<RecordedStreamSession>(*m_api, m_channels.GetIdMapper(), m_logger);

  m_connThread = std::thread(&EmbyPVRClient::ConnectionLoop, this);
}

EmbyPVRClient::~EmbyPVRClient() {
  m_stopRequested.store(true);
  m_connCv.notify_all();
  if (m_connThread.joinable()) {
    m_connThread.join();
  }

  if (m_liveSession) {
    m_liveSession->Close();
  }
  if (m_recordedSession) {
    m_recordedSession->Close();
  }
  ClosePendingUrlLiveStream();
  ClosePendingUrlRecordingStream();
  TimeshiftBuffer::CleanupStaleFiles(m_timeshiftDir);
}

void EmbyPVRClient::LoadConfig(const kodi::addon::IInstanceInfo& instance) {
  m_config.serverUrl = GetInstanceSettingString("server_url", "http://127.0.0.1:8096");
  m_config.username = GetInstanceSettingString("username", "");
  m_config.password = GetInstanceSettingString("password", "");
  m_config.verifySsl = GetInstanceSettingBoolean("verify_ssl", true);
  m_config.connectTimeoutSec = std::clamp(GetInstanceSettingInt("connect_timeout", 15), 5, 60);

  m_config.includeRadio = GetInstanceSettingBoolean("include_radio", false);
  m_config.groupFavorites = GetInstanceSettingBoolean("group_favorites", true);
  m_config.groupTags = GetInstanceSettingBoolean("group_tags", true);
  m_config.epgDays = std::clamp(GetInstanceSettingInt("epg_days", 3), 1, 14);
  m_config.epgChunkHours = std::clamp(GetInstanceSettingInt("epg_chunk_hours", 24), 6, 72);

  const int modeVal = GetInstanceSettingInt("stream_mode", 0);
  m_config.streamMode =
      (modeVal == 1) ? StreamMode::DirectUrlOrHls : StreamMode::DirectManaged;

  const int tsModeVal = GetInstanceSettingInt("timeshift_mode", 1);
  if (tsModeVal == 0) {
    m_config.timeshiftMode = TimeshiftMode::Off;
  } else if (tsModeVal == 2) {
    m_config.timeshiftMode = TimeshiftMode::ServerBuffer;
  } else {
    m_config.timeshiftMode = TimeshiftMode::LocalDisk;
  }

  m_config.timeshiftMaxMb = std::clamp(GetInstanceSettingInt("timeshift_max_mb", 1024), 128, 8192);
  m_config.serverBufferUseInputstreamAdaptive =
      GetInstanceSettingBoolean("server_buffer_use_isa", true);

  m_config.transcodingEnabled = GetInstanceSettingBoolean("transcoding_enabled", false);
  const int vCodecIdx = GetInstanceSettingInt("transcode_video_codec", 0);
  m_config.transcodeVideoCodec = (vCodecIdx == 1) ? "hevc" : "h264";

  const int aCodecIdx = GetInstanceSettingInt("transcode_audio_codec", 0);
  if (aCodecIdx == 1) {
    m_config.transcodeAudioCodec = "ac3";
  } else if (aCodecIdx == 2) {
    m_config.transcodeAudioCodec = "copy";
  } else {
    m_config.transcodeAudioCodec = "aac";
  }
  m_config.transcodeMaxBitrateMbps =
      std::clamp(GetInstanceSettingInt("transcode_max_bitrate", 8), 1, 40);
  m_config.transcodeMaxHeight = GetInstanceSettingInt("transcode_max_height", 0);
  m_config.dvrRefreshIntervalSec =
      std::clamp(GetInstanceSettingInt("dvr_refresh_interval", 60), 15, 300);

  const std::string favLabel = kodi::addon::GetLocalizedString(30070, "Favorites");
  m_config.favoritesGroupName = favLabel.empty() ? "Favorites" : favLabel;

#define EMBY_STRINGIFY_IMPL(x) #x
#define EMBY_STRINGIFY(x) EMBY_STRINGIFY_IMPL(x)

  m_config.deviceId = MakeStableDeviceId(instance);
  m_config.deviceName = PlatformDeviceName();
#ifdef PVR_EMBY_VERSION
  m_config.clientVersion = EMBY_STRINGIFY(PVR_EMBY_VERSION);
#else
  m_config.clientVersion = "0.2.1";
#endif
  m_timeshiftDir =
      std::filesystem::u8path(kodi::addon::GetUserPath("timeshift_" + m_config.deviceId));
}

void EmbyPVRClient::ConnectionLoop() {
  {
    std::unique_lock<std::mutex> lock(m_connMutex);
    if (m_connCv.wait_for(lock, std::chrono::milliseconds(500),
                          [this]() { return m_stopRequested.load(); })) {
      return;
    }
  }

  const std::string normalizedUrl = NormalizeBaseUrl(m_config.serverUrl);
  const std::string connLabel = normalizedUrl.empty() ? m_config.serverUrl : normalizedUrl;

  if (normalizedUrl.empty() || m_config.username.empty()) {
    m_logger.Warning("Emby Server URL or username is not configured");
    ConnectionStateChange(
        connLabel, PVR_CONNECTION_STATE_ACCESS_DENIED,
        kodi::addon::GetLocalizedString(30074, "Missing Emby Server URL or username"));
    return;
  }

  ConnectionStateChange(connLabel, PVR_CONNECTION_STATE_CONNECTING, "");

  int backoffSec = 5;
  bool connected = false;
  while (!m_stopRequested.load()) {
    std::string authErr;
    const AuthResult authRes = m_auth->Authenticate(&authErr);

    if (authRes == AuthResult::InvalidCredentials) {
      ConnectionStateChange(
          connLabel, PVR_CONNECTION_STATE_ACCESS_DENIED,
          kodi::addon::GetLocalizedString(30072, "Authentication failed"));
      return;
    }

    if (authRes == AuthResult::Ok) {
      if (auto srv = m_api->GetServerInfo()) {
        std::lock_guard<std::mutex> lock(m_serverInfoMutex);
        m_serverInfo = *srv;
      }

      const bool channelsLoaded = m_channels.Refresh(*m_api, m_config);
      if (channelsLoaded) {
        m_logger.Info("Built " + std::to_string(m_channels.GetChannelGroupCount()) +
                      " channel groups from Emby");
        ConnectionStateChange(
            connLabel, PVR_CONNECTION_STATE_CONNECTED,
            kodi::addon::GetLocalizedString(30071, "Connected to Emby Server"));
        TriggerChannelUpdate();
        TriggerChannelGroupsUpdate();
        m_dvr.RefreshAll(*m_api, m_channels.GetIdMapper());
        TriggerTimerUpdate();
        TriggerRecordingUpdate();
        connected = true;
        break;
      }
    }

    ConnectionStateChange(
        connLabel, PVR_CONNECTION_STATE_SERVER_UNREACHABLE,
        kodi::addon::GetLocalizedString(30073, "Unable to reach Emby Server"));

    std::unique_lock<std::mutex> lock(m_connMutex);
    m_connCv.wait_for(lock, std::chrono::seconds(backoffSec),
                      [this]() { return m_stopRequested.load(); });
    backoffSec = std::min(backoffSec * 2, 60);
  }

  if (!connected) {
    return;
  }

  // Periodic background DVR sync so timers/recordings created outside Kodi appear automatically.
  while (!m_stopRequested.load()) {
    std::unique_lock<std::mutex> lock(m_connMutex);
    if (m_connCv.wait_for(lock, std::chrono::seconds(m_config.dvrRefreshIntervalSec),
                          [this]() { return m_stopRequested.load(); })) {
      break;
    }
    lock.unlock();

    m_dvr.RefreshAll(*m_api, m_channels.GetIdMapper());
    TriggerTimerUpdate();
    TriggerRecordingUpdate();
  }
}

ADDON_STATUS EmbyPVRClient::SetInstanceSetting(const std::string& settingName,
                                               const kodi::addon::CSettingValue& settingValue) {
  (void)settingValue;
  m_logger.Info("Instance setting changed (" + settingName + "); requesting restart");
  return ADDON_STATUS_NEED_RESTART;
}

PVR_ERROR EmbyPVRClient::GetCapabilities(kodi::addon::PVRCapabilities& capabilities) {
  capabilities.SetSupportsTV(true);
  capabilities.SetSupportsRadio(m_config.includeRadio);
  capabilities.SetSupportsEPG(true);
  capabilities.SetSupportsChannelGroups(m_config.groupFavorites || m_config.groupTags);
  capabilities.SetHandlesInputStream(true);
  capabilities.SetHandlesDemuxing(false);

  capabilities.SetSupportsRecordings(true);
  capabilities.SetSupportsRecordingsDelete(true);
  capabilities.SetSupportsRecordingPlayCount(true);
  capabilities.SetSupportsLastPlayedPosition(true);
  capabilities.SetSupportsRecordingSize(true);
  capabilities.SetSupportsTimers(true);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetBackendName(std::string& name) {
  std::lock_guard<std::mutex> lock(m_serverInfoMutex);
  name = m_serverInfo.serverName.empty() ? "Emby Server" : m_serverInfo.serverName;
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetBackendVersion(std::string& version) {
  std::lock_guard<std::mutex> lock(m_serverInfoMutex);
  version = m_serverInfo.version.empty() ? "unknown" : m_serverInfo.version;
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetConnectionString(std::string& connection) {
  const std::string normalized = NormalizeBaseUrl(m_config.serverUrl);
  connection = normalized.empty() ? m_config.serverUrl : normalized;
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetBackendHostname(std::string& hostname) {
  hostname = ExtractHost(NormalizeBaseUrl(m_config.serverUrl));
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetChannelsAmount(int& amount) {
  amount = m_channels.GetChannelCount();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetChannels(bool radio, kodi::addon::PVRChannelsResultSet& results) {
  if (radio && !m_config.includeRadio) {
    return PVR_ERROR_NO_ERROR;
  }

  const auto list = m_channels.GetChannels(radio);
  for (const auto& ch : list) {
    kodi::addon::PVRChannel kodiCh;
    kodiCh.SetUniqueId(ch.uniqueId);
    kodiCh.SetIsRadio(ch.isRadio);
    kodiCh.SetChannelNumber(ch.channelNumber);
    kodiCh.SetSubChannelNumber(ch.subChannelNumber);
    kodiCh.SetChannelName(ch.name);
    if (!ch.iconUrl.empty()) {
      kodiCh.SetIconPath(ch.iconUrl);
    }
    results.Add(kodiCh);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetChannelGroupsAmount(int& amount) {
  amount = m_channels.GetChannelGroupCount();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetChannelGroups(bool radio,
                                          kodi::addon::PVRChannelGroupsResultSet& results) {
  if (radio && !m_config.includeRadio) {
    return PVR_ERROR_NO_ERROR;
  }

  const auto groups = m_channels.GetChannelGroups(radio);
  unsigned int pos = 1;
  for (const auto& g : groups) {
    kodi::addon::PVRChannelGroup kodiGroup;
    kodiGroup.SetGroupName(g.name);
    kodiGroup.SetIsRadio(g.isRadio);
    kodiGroup.SetPosition(pos++);
    results.Add(kodiGroup);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetChannelGroupMembers(
    const kodi::addon::PVRChannelGroup& group,
    kodi::addon::PVRChannelGroupMembersResultSet& results) {
  const auto members = m_channels.GetChannelGroupMembers(group.GetGroupName(), group.GetIsRadio());
  for (const auto& ch : members) {
    kodi::addon::PVRChannelGroupMember member;
    member.SetGroupName(group.GetGroupName());
    member.SetChannelUniqueId(ch.uniqueId);
    member.SetChannelNumber(ch.channelNumber);
    member.SetSubChannelNumber(ch.subChannelNumber);
    results.Add(member);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetEPGForChannel(int channelUid,
                                          time_t start,
                                          time_t end,
                                          kodi::addon::PVREPGTagsResultSet& results) {
  if (channelUid <= 0) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }

  const auto embyChannelId = m_channels.FindEmbyChannelId(static_cast<uint32_t>(channelUid));
  if (!embyChannelId.has_value()) {
    return PVR_ERROR_NO_ERROR;
  }

  const std::time_t maxHorizon =
      std::time(nullptr) + static_cast<std::time_t>(m_config.epgDays) * 86400;
  const std::time_t clampedEnd = (end > 0) ? std::min(end, maxHorizon) : maxHorizon;
  if (clampedEnd <= start) {
    return PVR_ERROR_NO_ERROR;
  }

  std::vector<EmbyProgram> programs;
  if (!m_api->GetPrograms({*embyChannelId}, start, clampedEnd, m_channels.GetIdMapper(), programs)) {
    return PVR_ERROR_SERVER_ERROR;
  }

  for (const auto& prog : programs) {
    kodi::addon::PVREPGTag tag;
    tag.SetUniqueBroadcastId(prog.uniqueBroadcastId);
    tag.SetUniqueChannelId(prog.channelUniqueId);
    tag.SetTitle(prog.title);
    tag.SetStartTime(prog.startTime);
    tag.SetEndTime(prog.endTime);

    if (!prog.overview.empty()) {
      tag.SetPlot(prog.overview);
    }
    if (!prog.originalTitle.empty()) {
      tag.SetOriginalTitle(prog.originalTitle);
    }
    if (!prog.episodeTitle.empty()) {
      tag.SetEpisodeName(prog.episodeTitle);
    }
    if (prog.seasonNumber >= 0) {
      tag.SetSeriesNumber(prog.seasonNumber);
    }
    if (prog.episodeNumber >= 0) {
      tag.SetEpisodeNumber(prog.episodeNumber);
    }
    if (prog.year > 0) {
      tag.SetYear(prog.year);
    }
    if (!prog.firstAired.empty()) {
      tag.SetFirstAired(prog.firstAired);
    }
    if (!prog.iconUrl.empty()) {
      tag.SetIconPath(prog.iconUrl);
    }

    tag.SetGenreType(prog.genreType);
    tag.SetGenreSubType(prog.genreSubType);
    if (!prog.genreDescription.empty()) {
      tag.SetGenreDescription(prog.genreDescription);
    }

    unsigned int flags = EPG_TAG_FLAG_UNDEFINED;
    if (prog.isSeries) {
      flags |= EPG_TAG_FLAG_IS_SERIES;
    }
    if (prog.isLive) {
      flags |= EPG_TAG_FLAG_IS_LIVE;
    }
    if (prog.isPremiere) {
      flags |= EPG_TAG_FLAG_IS_PREMIERE;
    }
    if (!prog.isRepeat && (prog.isSeries || prog.isPremiere)) {
      flags |= EPG_TAG_FLAG_IS_NEW;
    }
    tag.SetFlags(flags);

    results.Add(tag);
  }

  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetRecordingsAmount(bool deleted, int& amount) {
  if (deleted) {
    amount = 0;
    return PVR_ERROR_NO_ERROR;
  }
  amount = m_dvr.GetRecordingCount();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetRecordings(bool deleted, kodi::addon::PVRRecordingsResultSet& results) {
  if (deleted) {
    return PVR_ERROR_NO_ERROR;
  }

  m_dvr.RefreshRecordings(*m_api, m_channels.GetIdMapper());
  const auto recordings = m_dvr.GetRecordings();
  for (const auto& rec : recordings) {
    kodi::addon::PVRRecording kodiRec;
    kodiRec.SetRecordingId(rec.embyId);
    kodiRec.SetTitle(rec.title);
    if (!rec.episodeTitle.empty()) {
      kodiRec.SetEpisodeName(rec.episodeTitle);
    }
    kodiRec.SetSeriesNumber(rec.seasonNumber >= 0 ? rec.seasonNumber
                                                  : PVR_RECORDING_INVALID_SERIES_EPISODE);
    kodiRec.SetEpisodeNumber(rec.episodeNumber >= 0 ? rec.episodeNumber
                                                    : PVR_RECORDING_INVALID_SERIES_EPISODE);
    if (rec.year > 0) {
      kodiRec.SetYear(rec.year);
    }
    if (!rec.seriesName.empty()) {
      kodiRec.SetDirectory(rec.seriesName);
    }
    if (!rec.overview.empty()) {
      kodiRec.SetPlot(rec.overview);
    }
    if (!rec.channelName.empty()) {
      kodiRec.SetChannelName(rec.channelName);
    }
    kodiRec.SetChannelUid(rec.channelUniqueId > 0 ? rec.channelUniqueId
                                                  : PVR_RECORDING_VALUE_NOT_AVAILABLE);
    kodiRec.SetChannelType(rec.isRadio ? PVR_RECORDING_CHANNEL_TYPE_RADIO
                                       : PVR_RECORDING_CHANNEL_TYPE_TV);
    kodiRec.SetRecordingTime(rec.startTime);
    kodiRec.SetDuration(std::max(0, rec.durationSec));
    if (!rec.firstAired.empty()) {
      kodiRec.SetFirstAired(rec.firstAired);
    }
    kodiRec.SetGenreType(rec.genreType);
    kodiRec.SetGenreSubType(rec.genreSubType);
    if (!rec.genreDescription.empty()) {
      kodiRec.SetGenreDescription(rec.genreDescription);
    }
    if (!rec.iconUrl.empty()) {
      kodiRec.SetIconPath(rec.iconUrl);
    }
    if (!rec.thumbnailUrl.empty()) {
      kodiRec.SetThumbnailPath(rec.thumbnailUrl);
    }
    if (!rec.fanartUrl.empty()) {
      kodiRec.SetFanartPath(rec.fanartUrl);
    }
    kodiRec.SetPlayCount(std::max(0, rec.playCount));
    kodiRec.SetLastPlayedPosition(std::max(0, rec.lastPlayedPositionSec));
    kodiRec.SetIsDeleted(0);
    if (rec.sizeInBytes >= 0) {
      kodiRec.SetSizeInBytes(rec.sizeInBytes);
    }

    unsigned int flags = PVR_RECORDING_FLAG_UNDEFINED;
    if (rec.isSeries) {
      flags |= PVR_RECORDING_FLAG_IS_SERIES;
    }
    if (rec.isLive) {
      flags |= PVR_RECORDING_FLAG_IS_LIVE;
    }
    if (rec.isPremiere) {
      flags |= PVR_RECORDING_FLAG_IS_PREMIERE;
    }
    kodiRec.SetFlags(flags);

    results.Add(kodiRec);
  }
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::DeleteRecording(const kodi::addon::PVRRecording& recording) {
  if (recording.GetRecordingId().empty()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }
  if (!m_api->DeleteRecording(recording.GetRecordingId())) {
    return PVR_ERROR_SERVER_ERROR;
  }
  m_dvr.RefreshRecordings(*m_api, m_channels.GetIdMapper());
  TriggerRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetRecordingSize(const kodi::addon::PVRRecording& recording,
                                          int64_t& size) {
  const std::string recId = recording.GetRecordingId();
  if (recId.empty()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }
  if (const auto fresh = m_api->GetRecording(recId, m_channels.GetIdMapper())) {
    if (fresh->sizeInBytes >= 0) {
      size = fresh->sizeInBytes;
      return PVR_ERROR_NO_ERROR;
    }
  }
  if (const auto cached = m_dvr.FindRecording(recId)) {
    if (cached->sizeInBytes >= 0) {
      size = cached->sizeInBytes;
      return PVR_ERROR_NO_ERROR;
    }
  }
  return PVR_ERROR_NOT_IMPLEMENTED;
}

PVR_ERROR EmbyPVRClient::SetRecordingPlayCount(const kodi::addon::PVRRecording& recording,
                                               int count) {
  const std::string recId = recording.GetRecordingId();
  if (recId.empty()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }
  if (!m_api->SetRecordingPlayed(recId, count > 0)) {
    return PVR_ERROR_SERVER_ERROR;
  }
  m_dvr.RefreshRecordings(*m_api, m_channels.GetIdMapper());
  TriggerRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::SetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording,
                                                        int lastplayedposition) {
  const std::string recId = recording.GetRecordingId();
  if (recId.empty()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }
  m_api->SetRecordingResumePosition(recId, lastplayedposition);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetRecordingLastPlayedPosition(const kodi::addon::PVRRecording& recording,
                                                        int& position) {
  if (const auto cached = m_dvr.FindRecording(recording.GetRecordingId())) {
    position = std::max(0, cached->lastPlayedPositionSec);
    return PVR_ERROR_NO_ERROR;
  }
  position = 0;
  return PVR_ERROR_NO_ERROR;
}

void EmbyPVRClient::ClosePendingUrlRecordingStream() {
  std::optional<EmbyPlaybackInfo> prev;
  {
    std::lock_guard<std::mutex> lock(m_urlStreamMutex);
    prev = m_activeUrlRecording;
    m_activeUrlRecording.reset();
  }
  if (prev.has_value()) {
    m_api->ReportPlaybackStopped(*prev, 0);
    if ((prev->isTranscoding || prev->isHls) && !prev->playSessionId.empty()) {
      m_api->StopActiveEncoding(prev->playSessionId);
    }
  }
}

PVR_ERROR EmbyPVRClient::GetRecordingStreamProperties(
    const kodi::addon::PVRRecording& recording,
    std::vector<kodi::addon::PVRStreamProperty>& properties) {
  const std::string recId = recording.GetRecordingId();
  if (recId.empty()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }

  bool isInProgress = false;
  if (const auto fresh = m_api->GetRecording(recId, m_channels.GetIdMapper())) {
    isInProgress = fresh->isInProgress;
  } else if (const auto cached = m_dvr.FindRecording(recId)) {
    isInProgress = cached->isInProgress;
  }

  // Use HLS/URL playback when transcoding, URL mode, or ISA handles in-progress/server-buffered seekable HLS;
  // otherwise return NOT_IMPLEMENTED so Kodi uses OpenRecordedStream (direct .ts with byte-range seeking).
  const bool useUrlProps =
      m_config.transcodingEnabled ||
      (m_config.streamMode == StreamMode::DirectUrlOrHls) ||
      ((isInProgress || m_config.timeshiftMode == TimeshiftMode::ServerBuffer) &&
       IsInputStreamAdaptiveReady());
  if (!useUrlProps) {
    return PVR_ERROR_NOT_IMPLEMENTED;
  }

  ClosePendingUrlRecordingStream();

  const auto playbackInfo = m_api->OpenRecordingPlayback(recId, isInProgress, /*forceHls=*/true);
  if (!playbackInfo.has_value() || playbackInfo->streamUrl.empty()) {
    return PVR_ERROR_SERVER_ERROR;
  }

  m_logger.Info("Providing recording stream URL for '" + recording.GetTitle() +
                "' (inProgress=" + (isInProgress ? "true" : "false") +
                ", isHls=" + (playbackInfo->isHls ? "true" : "false") +
                ", transcode=" + (playbackInfo->isTranscoding ? "true" : "false") + ")");

  {
    std::lock_guard<std::mutex> lock(m_urlStreamMutex);
    m_activeUrlRecording = *playbackInfo;
  }
  m_api->ReportPlaybackStart(*playbackInfo, 0);

  PopulateStreamProperties(*playbackInfo, /*isRealtime=*/false, /*playFromBeginning=*/true,
                           properties);
  return PVR_ERROR_NO_ERROR;
}

#ifdef KODI_PVR_PIERS
bool EmbyPVRClient::OpenRecordedStream(const kodi::addon::PVRRecording& recording,
                                         int64_t& streamId) {
#else
bool EmbyPVRClient::OpenRecordedStream(const kodi::addon::PVRRecording& recording) {
#endif
  const std::string recId = recording.GetRecordingId();
  if (recId.empty()) {
    return false;
  }

  bool isInProgress = false;
  int64_t knownSize = recording.GetSizeInBytes();
  int durationSec = recording.GetDuration();
  std::time_t recStartTime = recording.GetRecordingTime();
  if (const auto fresh = m_api->GetRecording(recId, m_channels.GetIdMapper())) {
    isInProgress = fresh->isInProgress;
    if (fresh->sizeInBytes > knownSize) {
      knownSize = fresh->sizeInBytes;
    }
    if (fresh->durationSec > 0) {
      durationSec = fresh->durationSec;
    }
    if (fresh->startTime > 0) {
      recStartTime = fresh->startTime;
    }
  } else if (const auto cached = m_dvr.FindRecording(recId)) {
    isInProgress = cached->isInProgress;
    if (cached->sizeInBytes > knownSize) {
      knownSize = cached->sizeInBytes;
    }
    if (cached->durationSec > 0) {
      durationSec = cached->durationSec;
    }
    if (cached->startTime > 0) {
      recStartTime = cached->startTime;
    }
  }

  const auto playbackInfo = m_api->OpenRecordingPlayback(recId, isInProgress);
  if (!playbackInfo.has_value()) {
    return false;
  }
  if (playbackInfo->durationSec > 0 && durationSec <= 0) {
    durationSec = playbackInfo->durationSec;
  }

  if (!m_recordedSession->Open(*playbackInfo, m_auth->BuildAuthHeaders(),
                               m_config.connectTimeoutSec, m_config.verifySsl, knownSize,
                               durationSec, recStartTime)) {
    return false;
  }

#ifdef KODI_PVR_PIERS
  streamId = m_nextRecordedStreamId.fetch_add(1);
  m_activeRecordedStreamId.store(streamId);
#endif
  m_logger.Info("Opened recording playback from beginning for '" + recording.GetTitle() +
                "' (inProgress=" + (isInProgress ? "true" : "false") +
                ", transcode=" + (playbackInfo->isTranscoding ? "true" : "false") + ")");
  return true;
}

#ifdef KODI_PVR_PIERS
void EmbyPVRClient::CloseRecordedStream(int64_t streamId) {
  (void)streamId;
  m_activeRecordedStreamId.store(0);
#else
void EmbyPVRClient::CloseRecordedStream() {
#endif
  if (m_recordedSession) {
    m_recordedSession->Close();
  }
}

#ifdef KODI_PVR_PIERS
int EmbyPVRClient::ReadRecordedStream(int64_t streamId, unsigned char* buffer, unsigned int size) {
  (void)streamId;
#else
int EmbyPVRClient::ReadRecordedStream(unsigned char* buffer, unsigned int size) {
#endif
  if (!m_recordedSession) {
    return -1;
  }
  return m_recordedSession->Read(buffer, size);
}

#ifdef KODI_PVR_PIERS
int64_t EmbyPVRClient::SeekRecordedStream(int64_t streamId, int64_t position, int whence) {
  (void)streamId;
#else
int64_t EmbyPVRClient::SeekRecordedStream(int64_t position, int whence) {
#endif
  if (!m_recordedSession) {
    return -1;
  }
  return m_recordedSession->Seek(position, whence);
}

#ifdef KODI_PVR_PIERS
int64_t EmbyPVRClient::LengthRecordedStream(int64_t streamId) {
  (void)streamId;
#else
int64_t EmbyPVRClient::LengthRecordedStream() {
#endif
  if (!m_recordedSession) {
    return -1;
  }
  return m_recordedSession->Length();
}

PVR_ERROR EmbyPVRClient::GetTimerTypes(std::vector<kodi::addon::PVRTimerType>& types) {
  const std::vector<kodi::addon::PVRTypeIntValue> dupValues = {
      {0, kodi::addon::GetLocalizedString(30080, "Record all episodes")},
      {1, kodi::addon::GetLocalizedString(30081, "Record only new episodes")},
  };
  const std::vector<kodi::addon::PVRTypeIntValue> maxRecValues = {
      {0, kodi::addon::GetLocalizedString(30082, "Keep all episodes")},
      {1, "1"},
      {2, "2"},
      {3, "3"},
      {5, "5"},
      {10, "10"},
      {20, "20"},
  };

  // 1. EPG-based one-shot recording
  {
    kodi::addon::PVRTimerType t;
    t.SetId(kTimerTypeOneShotEpg);
    t.SetDescription(kodi::addon::GetLocalizedString(30083, "One-time (EPG)"));
    t.SetAttributes(PVR_TIMER_TYPE_REQUIRES_EPG_TAG_ON_CREATE | PVR_TIMER_TYPE_SUPPORTS_CHANNELS |
                    PVR_TIMER_TYPE_SUPPORTS_START_TIME | PVR_TIMER_TYPE_SUPPORTS_END_TIME |
                    PVR_TIMER_TYPE_SUPPORTS_START_MARGIN | PVR_TIMER_TYPE_SUPPORTS_END_MARGIN |
                    PVR_TIMER_TYPE_SUPPORTS_PRIORITY);
    types.push_back(t);
  }

  // 2. Manual one-shot time recording
  {
    kodi::addon::PVRTimerType t;
    t.SetId(kTimerTypeOneShotManual);
    t.SetDescription(kodi::addon::GetLocalizedString(30084, "One-time (Manual)"));
    t.SetAttributes(PVR_TIMER_TYPE_IS_MANUAL | PVR_TIMER_TYPE_FORBIDS_EPG_TAG_ON_CREATE |
                    PVR_TIMER_TYPE_SUPPORTS_CHANNELS | PVR_TIMER_TYPE_SUPPORTS_START_TIME |
                    PVR_TIMER_TYPE_SUPPORTS_END_TIME | PVR_TIMER_TYPE_SUPPORTS_START_MARGIN |
                    PVR_TIMER_TYPE_SUPPORTS_END_MARGIN | PVR_TIMER_TYPE_SUPPORTS_PRIORITY);
    types.push_back(t);
  }

  // 3. EPG-based series rule
  {
    kodi::addon::PVRTimerType t;
    t.SetId(kTimerTypeSeriesEpg);
    t.SetDescription(kodi::addon::GetLocalizedString(30085, "Series recording (EPG)"));
    t.SetAttributes(PVR_TIMER_TYPE_IS_REPEATING | PVR_TIMER_TYPE_REQUIRES_EPG_TAG_ON_CREATE |
                    PVR_TIMER_TYPE_SUPPORTS_CHANNELS | PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL |
                    PVR_TIMER_TYPE_SUPPORTS_START_TIME | PVR_TIMER_TYPE_SUPPORTS_END_TIME |
                    PVR_TIMER_TYPE_SUPPORTS_START_ANYTIME | PVR_TIMER_TYPE_SUPPORTS_END_ANYTIME |
                    PVR_TIMER_TYPE_SUPPORTS_WEEKDAYS |
                    PVR_TIMER_TYPE_SUPPORTS_RECORD_ONLY_NEW_EPISODES |
                    PVR_TIMER_TYPE_SUPPORTS_START_MARGIN | PVR_TIMER_TYPE_SUPPORTS_END_MARGIN |
                    PVR_TIMER_TYPE_SUPPORTS_MAX_RECORDINGS | PVR_TIMER_TYPE_SUPPORTS_PRIORITY);
    t.SetPreventDuplicateEpisodes(dupValues, 0);
    t.SetMaxRecordings(maxRecValues, 0);
    types.push_back(t);
  }

  // 4. Manual repeating / series rule
  {
    kodi::addon::PVRTimerType t;
    t.SetId(kTimerTypeSeriesManual);
    t.SetDescription(kodi::addon::GetLocalizedString(30086, "Series recording (Manual)"));
    t.SetAttributes(PVR_TIMER_TYPE_IS_MANUAL | PVR_TIMER_TYPE_IS_REPEATING |
                    PVR_TIMER_TYPE_FORBIDS_EPG_TAG_ON_CREATE | PVR_TIMER_TYPE_SUPPORTS_CHANNELS |
                    PVR_TIMER_TYPE_SUPPORTS_ANY_CHANNEL | PVR_TIMER_TYPE_SUPPORTS_START_TIME |
                    PVR_TIMER_TYPE_SUPPORTS_END_TIME | PVR_TIMER_TYPE_SUPPORTS_START_ANYTIME |
                    PVR_TIMER_TYPE_SUPPORTS_END_ANYTIME | PVR_TIMER_TYPE_SUPPORTS_WEEKDAYS |
                    PVR_TIMER_TYPE_SUPPORTS_RECORD_ONLY_NEW_EPISODES |
                    PVR_TIMER_TYPE_SUPPORTS_START_MARGIN | PVR_TIMER_TYPE_SUPPORTS_END_MARGIN |
                    PVR_TIMER_TYPE_SUPPORTS_MAX_RECORDINGS | PVR_TIMER_TYPE_SUPPORTS_PRIORITY);
    t.SetPreventDuplicateEpisodes(dupValues, 0);
    t.SetMaxRecordings(maxRecValues, 0);
    types.push_back(t);
  }

  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetTimersAmount(int& amount) {
  amount = m_dvr.GetTotalTimerCount();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetTimers(kodi::addon::PVRTimersResultSet& results) {
  m_dvr.RefreshTimers(*m_api, m_channels.GetIdMapper());

  const auto seriesTimers = m_dvr.GetSeriesTimers();
  for (const auto& st : seriesTimers) {
    kodi::addon::PVRTimer kodiTimer;
    kodiTimer.SetClientIndex(st.clientIndex);
    kodiTimer.SetParentClientIndex(PVR_TIMER_NO_PARENT);
    kodiTimer.SetState(PVR_TIMER_STATE_SCHEDULED);
    kodiTimer.SetTimerType(st.programEmbyId.empty() ? kTimerTypeSeriesManual
                                                     : kTimerTypeSeriesEpg);
    kodiTimer.SetTitle(st.title);
    if (!st.summary.empty()) {
      kodiTimer.SetSummary(st.summary);
    }
    kodiTimer.SetClientChannelUid(
        st.recordAnyChannel || st.channelUniqueId <= 0 ? PVR_TIMER_ANY_CHANNEL : st.channelUniqueId);
    kodiTimer.SetStartTime(st.startTime);
    kodiTimer.SetEndTime(st.endTime);
    kodiTimer.SetStartAnyTime(st.recordAnyTime);
    kodiTimer.SetEndAnyTime(st.recordAnyTime);
    kodiTimer.SetWeekdays(st.weekdaysMask != 0 ? st.weekdaysMask
                                               : static_cast<unsigned int>(PVR_WEEKDAY_ALLDAYS));
    kodiTimer.SetPreventDuplicateEpisodes(st.recordNewOnly ? 1u : 0u);
    kodiTimer.SetMarginStart(static_cast<unsigned int>(std::max(0, st.prePaddingSec / 60)));
    kodiTimer.SetMarginEnd(static_cast<unsigned int>(std::max(0, st.postPaddingSec / 60)));
    kodiTimer.SetMaxRecordings(st.keepUpTo);
    kodiTimer.SetPriority(st.priority);
    results.Add(kodiTimer);
  }

  const auto timers = m_dvr.GetTimers();
  for (const auto& t : timers) {
    kodi::addon::PVRTimer kodiTimer;
    kodiTimer.SetClientIndex(t.clientIndex);
    kodiTimer.SetParentClientIndex(t.parentClientIndex > 0 ? t.parentClientIndex
                                                         : PVR_TIMER_NO_PARENT);
    kodiTimer.SetState(MapTimerState(t.status));
    kodiTimer.SetTimerType(t.programEmbyId.empty() ? kTimerTypeOneShotManual
                                                   : kTimerTypeOneShotEpg);
    kodiTimer.SetTitle(t.title);
    if (!t.summary.empty()) {
      kodiTimer.SetSummary(t.summary);
    }
    kodiTimer.SetClientChannelUid(t.channelUniqueId > 0 ? t.channelUniqueId
                                                        : PVR_TIMER_ANY_CHANNEL);
    kodiTimer.SetStartTime(t.startTime);
    kodiTimer.SetEndTime(t.endTime);
    kodiTimer.SetEPGUid(t.epgUid > 0 ? t.epgUid : PVR_TIMER_NO_EPG_UID);
    kodiTimer.SetMarginStart(static_cast<unsigned int>(std::max(0, t.prePaddingSec / 60)));
    kodiTimer.SetMarginEnd(static_cast<unsigned int>(std::max(0, t.postPaddingSec / 60)));
    kodiTimer.SetPriority(t.priority);
    results.Add(kodiTimer);
  }

  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::AddTimer(const kodi::addon::PVRTimer& timer) {
  const unsigned int typeId = timer.GetTimerType();
  const bool isSeries = (typeId == kTimerTypeSeriesEpg || typeId == kTimerTypeSeriesManual);

  std::string channelEmbyId;
  if (timer.GetClientChannelUid() > 0) {
    if (const auto ch = m_channels.FindEmbyChannelId(static_cast<uint32_t>(timer.GetClientChannelUid()))) {
      channelEmbyId = *ch;
    }
  }

  std::string programEmbyId;
  if (timer.GetEPGUid() != PVR_TIMER_NO_EPG_UID) {
    if (const auto prog = m_channels.GetIdMapper().FindEmbyProgramId(timer.GetEPGUid())) {
      programEmbyId = *prog;
    }
  }

  bool ok = false;
  if (isSeries) {
    EmbySeriesTimer rule;
    rule.title = timer.GetTitle();
    rule.summary = timer.GetSummary();
    rule.channelEmbyId = channelEmbyId;
    rule.recordAnyChannel = (timer.GetClientChannelUid() == PVR_TIMER_ANY_CHANNEL);
    rule.recordAnyTime = timer.GetStartAnyTime();
    rule.recordNewOnly = (timer.GetPreventDuplicateEpisodes() != 0);
    rule.weekdaysMask = timer.GetWeekdays();
    rule.startTime = timer.GetStartTime();
    rule.endTime = timer.GetEndTime();
    rule.prePaddingSec = static_cast<int>(timer.GetMarginStart()) * 60;
    rule.postPaddingSec = static_cast<int>(timer.GetMarginEnd()) * 60;
    rule.keepUpTo = timer.GetMaxRecordings();
    rule.priority = timer.GetPriority();
    rule.programEmbyId = programEmbyId;
    ok = m_api->AddSeriesTimer(rule);
  } else {
    EmbyTimer oneShot;
    oneShot.title = timer.GetTitle();
    oneShot.summary = timer.GetSummary();
    oneShot.channelEmbyId = channelEmbyId;
    oneShot.programEmbyId = programEmbyId;
    oneShot.startTime = timer.GetStartTime();
    oneShot.endTime = timer.GetEndTime();
    oneShot.prePaddingSec = static_cast<int>(timer.GetMarginStart()) * 60;
    oneShot.postPaddingSec = static_cast<int>(timer.GetMarginEnd()) * 60;
    oneShot.priority = timer.GetPriority();
    ok = m_api->AddOneShotTimer(oneShot);
  }

  if (!ok) {
    return PVR_ERROR_SERVER_ERROR;
  }

  m_dvr.RefreshAll(*m_api, m_channels.GetIdMapper());
  TriggerTimerUpdate();
  TriggerRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::UpdateTimer(const kodi::addon::PVRTimer& timer) {
  const uint32_t idx = timer.GetClientIndex();
  bool ok = false;

  std::string channelEmbyId;
  if (timer.GetClientChannelUid() > 0) {
    if (const auto ch = m_channels.FindEmbyChannelId(static_cast<uint32_t>(timer.GetClientChannelUid()))) {
      channelEmbyId = *ch;
    }
  }

  if (const auto existingSeries = m_dvr.FindSeriesTimerByClientIndex(idx)) {
    EmbySeriesTimer rule = *existingSeries;
    rule.title = timer.GetTitle();
    if (!channelEmbyId.empty()) {
      rule.channelEmbyId = channelEmbyId;
    }
    rule.recordAnyChannel = (timer.GetClientChannelUid() == PVR_TIMER_ANY_CHANNEL);
    rule.recordAnyTime = timer.GetStartAnyTime();
    rule.recordNewOnly = (timer.GetPreventDuplicateEpisodes() != 0);
    rule.weekdaysMask = timer.GetWeekdays();
    rule.startTime = timer.GetStartTime();
    rule.endTime = timer.GetEndTime();
    rule.prePaddingSec = static_cast<int>(timer.GetMarginStart()) * 60;
    rule.postPaddingSec = static_cast<int>(timer.GetMarginEnd()) * 60;
    rule.keepUpTo = timer.GetMaxRecordings();
    rule.priority = timer.GetPriority();
    ok = m_api->UpdateSeriesTimer(rule);
  } else if (const auto existingTimer = m_dvr.FindTimerByClientIndex(idx)) {
    EmbyTimer t = *existingTimer;
    t.title = timer.GetTitle();
    if (!channelEmbyId.empty()) {
      t.channelEmbyId = channelEmbyId;
    }
    t.startTime = timer.GetStartTime();
    t.endTime = timer.GetEndTime();
    t.prePaddingSec = static_cast<int>(timer.GetMarginStart()) * 60;
    t.postPaddingSec = static_cast<int>(timer.GetMarginEnd()) * 60;
    t.priority = timer.GetPriority();
    ok = m_api->UpdateOneShotTimer(t);
  } else {
    return PVR_ERROR_INVALID_PARAMETERS;
  }

  if (!ok) {
    return PVR_ERROR_SERVER_ERROR;
  }

  m_dvr.RefreshAll(*m_api, m_channels.GetIdMapper());
  TriggerTimerUpdate();
  TriggerRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::DeleteTimer(const kodi::addon::PVRTimer& timer, bool forceDelete) {
  (void)forceDelete;
  const uint32_t idx = timer.GetClientIndex();
  bool ok = false;

  if (const auto existingSeries = m_dvr.FindSeriesTimerByClientIndex(idx)) {
    ok = m_api->DeleteSeriesTimer(existingSeries->embyId);
  } else if (const auto existingTimer = m_dvr.FindTimerByClientIndex(idx)) {
    ok = m_api->DeleteOneShotTimer(existingTimer->embyId);
  } else {
    return PVR_ERROR_INVALID_PARAMETERS;
  }

  if (!ok) {
    return PVR_ERROR_SERVER_ERROR;
  }

  m_dvr.RefreshAll(*m_api, m_channels.GetIdMapper());
  TriggerTimerUpdate();
  TriggerRecordingUpdate();
  return PVR_ERROR_NO_ERROR;
}

bool EmbyPVRClient::OpenLiveStream(const kodi::addon::PVRChannel& channel) {
  if (m_config.streamMode != StreamMode::DirectManaged ||
      m_config.timeshiftMode == TimeshiftMode::ServerBuffer) {
    return false;
  }

  const auto embyChannelId = m_channels.FindEmbyChannelId(channel.GetUniqueId());
  if (!embyChannelId.has_value()) {
    m_logger.Error("OpenLiveStream: unknown channel UID " + std::to_string(channel.GetUniqueId()));
    return false;
  }

  const auto t0 = std::chrono::steady_clock::now();
  const auto playbackInfo = m_api->OpenLiveStream(*embyChannelId, StreamMode::DirectManaged);
  const auto t1 = std::chrono::steady_clock::now();
  if (!playbackInfo.has_value()) {
    return false;
  }
  if (playbackInfo->isHls) {
    m_logger.Error("OpenLiveStream received HLS playlist for managed TS session; aborting ring-buffer open");
    m_api->ReportPlaybackStopped(*playbackInfo);
    if (!playbackInfo->playSessionId.empty()) {
      m_api->StopActiveEncoding(playbackInfo->playSessionId);
    }
    if (!playbackInfo->liveStreamId.empty()) {
      m_api->CloseLiveStream(playbackInfo->liveStreamId);
    }
    return false;
  }

  const bool useLocalTimeshift = (m_config.timeshiftMode == TimeshiftMode::LocalDisk);
  const bool opened = m_liveSession->Open(
      *playbackInfo, m_auth->BuildAuthHeaders(), m_config.connectTimeoutSec,
      m_config.verifySsl, useLocalTimeshift, m_timeshiftDir, m_config.timeshiftMaxMb);
  const auto t2 = std::chrono::steady_clock::now();

  const auto infoMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
  const auto openMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  m_logger.Info("Opened managed live stream for '" + channel.GetChannelName() + "' (container=" +
                playbackInfo->container + ", transcode=" + (playbackInfo->isTranscoding ? "true" : "false") +
                ", timeshift=" + (useLocalTimeshift ? "local" : "off") +
                ", playbackInfoMs=" + std::to_string(infoMs) +
                ", streamOpenMs=" + std::to_string(openMs) + ")");
  return opened;
}

void EmbyPVRClient::CloseLiveStream() {
  if (m_liveSession) {
    m_liveSession->Close();
  }
}

int EmbyPVRClient::ReadLiveStream(unsigned char* buffer, unsigned int size) {
  if (!m_liveSession) {
    return -1;
  }
  return m_liveSession->Read(buffer, size);
}

int64_t EmbyPVRClient::SeekLiveStream(int64_t position, int whence) {
  if (!m_liveSession) {
    return -1;
  }
  return m_liveSession->Seek(position, whence);
}

int64_t EmbyPVRClient::LengthLiveStream() {
  if (!m_liveSession) {
    return -1;
  }
  return m_liveSession->Length();
}

bool EmbyPVRClient::CanPauseStream() {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    return true;
  }
  return m_liveSession && m_liveSession->CanPause();
}

bool EmbyPVRClient::CanSeekStream() {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    return true;
  }
  return m_liveSession && m_liveSession->CanSeek();
}

void EmbyPVRClient::PauseStream(bool paused) {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    m_recordedSession->SetPaused(paused);
  }
  if (m_liveSession) {
    m_liveSession->SetPaused(paused);
  }
}

bool EmbyPVRClient::IsRealTimeStream() {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    return false;
  }
  return !m_liveSession || m_liveSession->IsRealTime();
}

PVR_ERROR EmbyPVRClient::GetStreamTimes(kodi::addon::PVRStreamTimes& times) {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    RecordedStreamSession::StreamTimes st;
    if (!m_recordedSession->GetStreamTimes(st)) {
      return PVR_ERROR_NOT_IMPLEMENTED;
    }
    times.SetStartTime(st.startTime);
    times.SetPTSStart(st.ptsStart);
    times.SetPTSBegin(st.ptsBegin);
    times.SetPTSEnd(st.ptsEnd);
    return PVR_ERROR_NO_ERROR;
  }
  if (!m_liveSession) {
    return PVR_ERROR_NOT_IMPLEMENTED;
  }
  TimeshiftBuffer::StreamTimes st;
  if (!m_liveSession->GetStreamTimes(st)) {
    return PVR_ERROR_NOT_IMPLEMENTED;
  }
  times.SetStartTime(st.startTime);
  times.SetPTSStart(st.ptsStart);
  times.SetPTSBegin(st.ptsBegin);
  times.SetPTSEnd(st.ptsEnd);
  return PVR_ERROR_NO_ERROR;
}

PVR_ERROR EmbyPVRClient::GetStreamReadChunkSize(int& chunksize) {
  if (m_recordedSession && m_recordedSession->IsOpen()) {
    chunksize = 65536;
    return PVR_ERROR_NO_ERROR;
  }
  if (m_liveSession && m_liveSession->IsTimeshiftActive()) {
    chunksize = 32768;
    return PVR_ERROR_NO_ERROR;
  }
  return PVR_ERROR_NOT_IMPLEMENTED;
}

void EmbyPVRClient::ClosePendingUrlLiveStream() {
  std::optional<EmbyPlaybackInfo> prev;
  {
    std::lock_guard<std::mutex> lock(m_urlStreamMutex);
    prev = m_activeUrlStream;
    m_activeUrlStream.reset();
  }
  if (prev.has_value()) {
    m_api->ReportPlaybackStopped(*prev);
    if ((prev->isTranscoding || prev->isHls) && !prev->playSessionId.empty()) {
      m_api->StopActiveEncoding(prev->playSessionId);
    }
  }
}

bool EmbyPVRClient::IsInputStreamAdaptiveReady(std::string* outVersion) const {
  if (!m_config.serverBufferUseInputstreamAdaptive) {
    return false;
  }
  std::string ver;
  bool enabled = false;
  if (!kodi::IsAddonAvailable("inputstream.adaptive", ver, enabled) || !enabled) {
    return false;
  }
  if (outVersion) {
    *outVersion = ver;
  }
  return true;
}

void EmbyPVRClient::PopulateStreamProperties(
    const EmbyPlaybackInfo& info,
    bool isRealtime,
    bool playFromBeginning,
    std::vector<kodi::addon::PVRStreamProperty>& properties) {
  std::string streamUrl = info.streamUrl;

  if (info.isHls && m_config.serverBufferUseInputstreamAdaptive) {
    std::string isaVer;
    if (IsInputStreamAdaptiveReady(&isaVer)) {
      m_logger.Info("Using inputstream.adaptive " + isaVer + " for HLS stream (realtime=" +
                    std::string(isRealtime ? "true" : "false") +
                    ", fromBeginning=" + (playFromBeginning ? "true" : "false") + ")");
      properties.emplace_back(PVR_STREAM_PROPERTY_STREAMURL, streamUrl);
      properties.emplace_back(PVR_STREAM_PROPERTY_INPUTSTREAM, "inputstream.adaptive");
      properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "application/x-mpegURL");
      properties.emplace_back("inputstream.adaptive.play_timeshift_buffer",
                              playFromBeginning ? "true" : "false");
      properties.emplace_back(PVR_STREAM_PROPERTY_ISREALTIMESTREAM,
                              isRealtime ? "true" : "false");
      return;
    }

    if (!m_notifiedMissingIsa.exchange(true)) {
      kodi::QueueNotification(
          QUEUE_INFO, "Emby PVR Client",
          kodi::addon::GetLocalizedString(
              30075,
              "InputStream Adaptive is not installed; using Kodi's built-in HLS player"));
    }
  }

  if (!m_config.verifySsl) {
    streamUrl += "|verifypeer=false";
  }

  properties.emplace_back(PVR_STREAM_PROPERTY_STREAMURL, streamUrl);
  properties.emplace_back(PVR_STREAM_PROPERTY_ISREALTIMESTREAM, isRealtime ? "true" : "false");
  if (info.isHls) {
    properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "application/x-mpegURL");
  } else {
    properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "video/mp2t");
  }
}

#ifdef KODI_PVR_PIERS
PVR_ERROR EmbyPVRClient::GetChannelStreamProperties(
    const kodi::addon::PVRChannel& channel,
    PVR_SOURCE source,
    std::vector<kodi::addon::PVRStreamProperty>& properties) {
  (void)source;
#else
PVR_ERROR EmbyPVRClient::GetChannelStreamProperties(
    const kodi::addon::PVRChannel& channel,
    std::vector<kodi::addon::PVRStreamProperty>& properties) {
#endif
  const bool useHlsProperties = (m_config.streamMode == StreamMode::DirectUrlOrHls) ||
                                (m_config.timeshiftMode == TimeshiftMode::ServerBuffer);
  if (!useHlsProperties) {
    return PVR_ERROR_NOT_IMPLEMENTED;
  }

  ClosePendingUrlLiveStream();

  const auto embyChannelId = m_channels.FindEmbyChannelId(channel.GetUniqueId());
  if (!embyChannelId.has_value()) {
    return PVR_ERROR_INVALID_PARAMETERS;
  }

  const auto playbackInfo = m_api->OpenLiveStream(*embyChannelId, StreamMode::DirectUrlOrHls);
  if (!playbackInfo.has_value() || playbackInfo->streamUrl.empty()) {
    return PVR_ERROR_SERVER_ERROR;
  }

  m_logger.Info("Providing stream URL for '" + channel.GetChannelName() + "' (container=" +
                playbackInfo->container + ", isHls=" + (playbackInfo->isHls ? "true" : "false") +
                ", transcode=" + (playbackInfo->isTranscoding ? "true" : "false") + ")");

  {
    std::lock_guard<std::mutex> lock(m_urlStreamMutex);
    m_activeUrlStream = *playbackInfo;
  }

  m_api->ReportPlaybackStart(*playbackInfo);
  PopulateStreamProperties(*playbackInfo, /*isRealtime=*/true, /*playFromBeginning=*/false,
                           properties);
  return PVR_ERROR_NO_ERROR;
}

} // namespace emby

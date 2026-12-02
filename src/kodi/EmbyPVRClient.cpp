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

} // namespace

EmbyPVRClient::EmbyPVRClient(const kodi::addon::IInstanceInfo& instance)
    : kodi::addon::CInstancePVRClient(instance), m_http(m_logger) {
  LoadConfig(instance);
  TimeshiftBuffer::CleanupStaleFiles(m_timeshiftDir);

  m_auth = std::make_unique<EmbyAuth>(m_config, m_http, m_logger);
  m_api = std::make_unique<EmbyApiClient>(m_config, *m_auth, m_http, m_logger);
  m_liveSession = std::make_unique<LiveStreamSession>(*m_api, m_logger);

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
  ClosePendingUrlLiveStream();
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
  m_config.timeshiftEnabled = GetInstanceSettingBoolean("timeshift_enabled", true);
  m_config.timeshiftMaxMb = std::clamp(GetInstanceSettingInt("timeshift_max_mb", 1024), 128, 8192);

  const std::string favLabel = kodi::addon::GetLocalizedString(30070, "Favorites");
  m_config.favoritesGroupName = favLabel.empty() ? "Favorites" : favLabel;

#define EMBY_STRINGIFY_IMPL(x) #x
#define EMBY_STRINGIFY(x) EMBY_STRINGIFY_IMPL(x)

  m_config.deviceId = MakeStableDeviceId(instance);
  m_config.deviceName = PlatformDeviceName();
#ifdef PVR_EMBY_VERSION
  m_config.clientVersion = EMBY_STRINGIFY(PVR_EMBY_VERSION);
#else
  m_config.clientVersion = "21.1.0";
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
    ConnectionStateChange(connLabel, PVR_CONNECTION_STATE_ACCESS_DENIED,
                          kodi::addon::GetLocalizedString(30074, "Missing Emby Server URL or username"));
    return;
  }

  ConnectionStateChange(connLabel, PVR_CONNECTION_STATE_CONNECTING, "");

  int backoffSec = 5;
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
        ConnectionStateChange(
            connLabel, PVR_CONNECTION_STATE_CONNECTED,
            kodi::addon::GetLocalizedString(30071, "Connected to Emby Server"));
        TriggerChannelUpdate();
        TriggerChannelGroupsUpdate();
        return;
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
  capabilities.SetHandlesInputStream(m_config.streamMode == StreamMode::DirectManaged);
  capabilities.SetHandlesDemuxing(false);
  capabilities.SetSupportsRecordings(false);
  capabilities.SetSupportsTimers(false);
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

bool EmbyPVRClient::OpenLiveStream(const kodi::addon::PVRChannel& channel) {
  if (m_config.streamMode != StreamMode::DirectManaged) {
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

  const bool opened = m_liveSession->Open(
      *playbackInfo, m_auth->BuildAuthHeaders(), m_config.connectTimeoutSec,
      m_config.verifySsl, m_config.timeshiftEnabled, m_timeshiftDir, m_config.timeshiftMaxMb);
  const auto t2 = std::chrono::steady_clock::now();

  const auto infoMs = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
  const auto openMs = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
  m_logger.Info("Opened managed live stream for '" + channel.GetChannelName() + "' (container=" +
                playbackInfo->container + ", isHls=" + (playbackInfo->isHls ? "true" : "false") +
                ", timeshift=" + (m_config.timeshiftEnabled ? "on" : "off") +
                ", playbackInfoMs=" + std::to_string(infoMs) +
                ", streamOpenMs=" + std::to_string(openMs) +
                ", liveStreamId=" + playbackInfo->liveStreamId + ")");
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
  return m_liveSession && m_liveSession->CanPause();
}

bool EmbyPVRClient::CanSeekStream() {
  return m_liveSession && m_liveSession->CanSeek();
}

void EmbyPVRClient::PauseStream(bool paused) {
  if (m_liveSession) {
    m_liveSession->SetPaused(paused);
  }
}

bool EmbyPVRClient::IsRealTimeStream() {
  return !m_liveSession || m_liveSession->IsRealTime();
}

PVR_ERROR EmbyPVRClient::GetStreamTimes(kodi::addon::PVRStreamTimes& times) {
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
  if (m_config.streamMode == StreamMode::DirectManaged) {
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
                ", liveStreamId=" + playbackInfo->liveStreamId + ")");

  {
    std::lock_guard<std::mutex> lock(m_urlStreamMutex);
    m_activeUrlStream = *playbackInfo;
  }

  m_api->ReportPlaybackStart(*playbackInfo);

  std::string streamUrl = playbackInfo->streamUrl;
  if (!m_config.verifySsl) {
    streamUrl += "|verifypeer=false";
  }

  properties.emplace_back(PVR_STREAM_PROPERTY_STREAMURL, streamUrl);
  properties.emplace_back(PVR_STREAM_PROPERTY_ISREALTIMESTREAM, "true");
  if (playbackInfo->isHls) {
    properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "application/x-mpegURL");
  } else {
    properties.emplace_back(PVR_STREAM_PROPERTY_MIMETYPE, "video/mp2t");
  }
  return PVR_ERROR_NO_ERROR;
}

} // namespace emby

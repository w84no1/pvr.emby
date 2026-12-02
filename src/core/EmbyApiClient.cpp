#include "core/EmbyApiClient.h"

#include "core/GenreMapper.h"
#include "core/TimeUtils.h"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <unordered_set>

namespace emby {

namespace {

int JsonIntOr(const nlohmann::json& obj, const char* key, int fallback) {
  if (!obj.contains(key) || obj[key].is_null()) {
    return fallback;
  }
  if (obj[key].is_number_integer()) {
    return obj[key].get<int>();
  }
  return fallback;
}

bool JsonBoolOr(const nlohmann::json& obj, const char* key, bool fallback) {
  if (!obj.contains(key) || obj[key].is_null()) {
    return fallback;
  }
  if (obj[key].is_boolean()) {
    return obj[key].get<bool>();
  }
  return fallback;
}

std::string JsonStringOr(const nlohmann::json& obj, const char* key, const std::string& fallback = "") {
  if (!obj.contains(key) || obj[key].is_null()) {
    return fallback;
  }
  if (obj[key].is_string()) {
    return obj[key].get<std::string>();
  }
  return fallback;
}

std::string AppendApiKeyIfMissing(const std::string& url, const std::string& token) {
  if (url.empty() || token.empty()) {
    return url;
  }
  if (url.find("api_key=") != std::string::npos || url.find("X-Emby-Token=") != std::string::npos) {
    return url;
  }
  const char sep = (url.find('?') == std::string::npos) ? '?' : '&';
  return url + sep + "api_key=" + UrlEncode(token);
}

nlohmann::json BuildKodiDeviceProfile(StreamMode mode) {
  const std::string transcodeContainer = "ts";
  const std::string transcodeProtocol = (mode == StreamMode::DirectUrlOrHls) ? "hls" : "http";

  return nlohmann::json{
      {"Name", "Kodi PVR Emby"},
      {"MaxStreamingBitrate", 120000000},
      {"MaxStaticBitrate", 120000000},
      {"DirectPlayProfiles",
       nlohmann::json::array({
           {{"Container", "ts,mpegts,mkv,mp4"},
            {"Type", "Video"},
            {"VideoCodec", "h264,hevc,mpeg2video,vc1,vp9,av1"},
            {"AudioCodec", "aac,ac3,eac3,mp2,mp3,dts,pcm_s16le"}},
           {{"Container", "mp3,aac,flac,ogg,ts"}, {"Type", "Audio"}},
       })},
      {"TranscodingProfiles",
       nlohmann::json::array({
           {{"Container", transcodeContainer},
            {"Type", "Video"},
            {"VideoCodec", "h264,hevc,mpeg2video"},
            {"AudioCodec", "aac,ac3,eac3,mp2,mp3"},
            {"Protocol", transcodeProtocol},
            {"Context", "Streaming"},
            {"CopyTimestamps", true}},
       })},
      {"ContainerProfiles", nlohmann::json::array()},
      {"CodecProfiles", nlohmann::json::array()},
      {"SubtitleProfiles", nlohmann::json::array()},
  };
}

} // namespace

EmbyApiClient::EmbyApiClient(const EmbyConfig& config,
                             EmbyAuth& auth,
                             IHttpClient& http,
                             ILogger& logger)
    : m_config(config), m_auth(auth), m_http(http), m_logger(logger) {}

HttpResponse EmbyApiClient::SendAuthenticated(const std::string& method,
                                              const std::string& apiPath,
                                              const std::string& jsonBody) {
  const std::string& baseUrl = m_auth.GetNormalizedBaseUrl();
  if (baseUrl.empty()) {
    return HttpResponse{0, "", "Invalid Emby server URL"};
  }

  if (!m_auth.GetSession().has_value()) {
    std::string authErr;
    if (m_auth.Authenticate(&authErr) != AuthResult::Ok) {
      return HttpResponse{401, "", authErr};
    }
  }

  auto perform = [&]() -> HttpResponse {
    HttpRequest req;
    req.method = method;
    req.url = BuildApiUrl(baseUrl, apiPath);
    req.headers = m_auth.BuildAuthHeaders();
    if (!jsonBody.empty()) {
      req.headers["Content-Type"] = "application/json";
      req.body = jsonBody;
    }
    req.timeoutSeconds = m_config.connectTimeoutSec;
    req.verifySsl = m_config.verifySsl;
    return m_http.Send(req);
  };

  HttpResponse resp = perform();
  if (resp.statusCode == 401) {
    m_logger.Info("Emby returned HTTP 401; invalidating session and re-authenticating");
    m_auth.InvalidateSession();
    if (m_auth.Authenticate() == AuthResult::Ok) {
      resp = perform();
    }
  }
  return resp;
}

std::string EmbyApiClient::BuildItemImageUrl(const std::string& itemId,
                                             const std::string& imageType,
                                             const std::string& tag,
                                             const std::string& accessToken) const {
  if (itemId.empty() || tag.empty()) {
    return {};
  }
  std::string url = BuildApiUrl(m_auth.GetNormalizedBaseUrl(),
                                "/Items/" + UrlEncode(itemId) + "/Images/" + imageType +
                                    "?tag=" + UrlEncode(tag) + "&maxHeight=240&quality=80");
  if (!accessToken.empty()) {
    url += "&api_key=" + UrlEncode(accessToken);
  }
  return url;
}

std::optional<EmbyServerInfo> EmbyApiClient::GetServerInfo() {
  const HttpResponse resp = SendAuthenticated("GET", "/System/Info");
  if (!resp.IsSuccess()) {
    m_logger.Warning("GetServerInfo failed: HTTP " + std::to_string(resp.statusCode));
    return std::nullopt;
  }
  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object()) {
      return std::nullopt;
    }
    EmbyServerInfo info;
    info.serverName = JsonStringOr(j, "ServerName", "Emby Server");
    info.version = JsonStringOr(j, "Version", "");
    info.id = JsonStringOr(j, "Id", "");
    return info;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("GetServerInfo JSON error: ") + ex.what());
    return std::nullopt;
  }
}

std::optional<EmbyLiveTvInfo> EmbyApiClient::GetLiveTvInfo() {
  const HttpResponse resp = SendAuthenticated("GET", "/LiveTv/Info");
  if (!resp.IsSuccess()) {
    return std::nullopt;
  }
  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object()) {
      return std::nullopt;
    }
    EmbyLiveTvInfo info;
    info.isEnabled = JsonBoolOr(j, "IsEnabled", false);
    if (j.contains("EnabledUsers") && j["EnabledUsers"].is_array()) {
      for (const auto& u : j["EnabledUsers"]) {
        if (u.is_string()) {
          info.enabledUsers.push_back(u.get<std::string>());
        }
      }
    }
    return info;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("GetLiveTvInfo JSON error: ") + ex.what());
    return std::nullopt;
  }
}

bool EmbyApiClient::GetChannels(bool includeRadio,
                                IdMapper& idMapper,
                                std::vector<EmbyChannel>& outChannels) {
  outChannels.clear();
  auto session = m_auth.GetSession();
  if (!session) {
    if (m_auth.Authenticate() != AuthResult::Ok) {
      return false;
    }
    session = m_auth.GetSession();
  }
  if (!session) {
    return false;
  }

  constexpr int kPageSize = 250;
  int startIndex = 0;
  int totalCount = -1;

  while (true) {
    const std::string path =
        "/LiveTv/Channels?UserId=" + UrlEncode(session->userId) +
        "&EnableImages=true&EnableUserData=true&Fields=Tags,ChannelInfo"
        "&AddCurrentProgram=false&StartIndex=" +
        std::to_string(startIndex) + "&Limit=" + std::to_string(kPageSize);

    const HttpResponse resp = SendAuthenticated("GET", path);
    if (!resp.IsSuccess()) {
      m_logger.Error("GetChannels failed: HTTP " + std::to_string(resp.statusCode));
      return false;
    }

    // Refresh token snapshot in case SendAuthenticated triggered a 401 re-auth
    const auto activeSession = m_auth.GetSession();
    const std::string token = activeSession ? activeSession->accessToken : session->accessToken;

    try {
      const auto j = nlohmann::json::parse(resp.body);
      if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array()) {
        m_logger.Error("GetChannels returned invalid JSON structure");
        return false;
      }

      if (totalCount < 0) {
        totalCount = JsonIntOr(j, "TotalRecordCount", -1);
      }

      const auto& items = j["Items"];
      if (items.empty()) {
        break;
      }

      for (const auto& item : items) {
        if (!item.is_object()) {
          continue;
        }

        const std::string channelType = JsonStringOr(item, "ChannelType", "TV");
        const bool isRadio = (channelType == "Radio");
        if (isRadio && !includeRadio) {
          continue;
        }

        const std::string embyId = JsonStringOr(item, "Id");
        if (embyId.empty()) {
          continue;
        }

        EmbyChannel ch;
        ch.embyId = embyId;
        ch.uniqueId = idMapper.GetOrCreateChannelUid(embyId);
        ch.name = JsonStringOr(item, "Name", "Channel");
        ch.isRadio = isRadio;

        std::string rawNumber = JsonStringOr(item, "ChannelNumber");
        if (rawNumber.empty()) {
          rawNumber = JsonStringOr(item, "Number");
        }
        if (!rawNumber.empty()) {
          const ParsedChannelNumber parsed = ParseChannelNumber(rawNumber);
          ch.channelNumber = parsed.major;
          ch.subChannelNumber = parsed.minor;
        } else {
          const int idxNum = JsonIntOr(item, "IndexNumber", 0);
          if (idxNum > 0) {
            ch.channelNumber = static_cast<unsigned int>(idxNum);
          }
        }

        if (item.contains("UserData") && item["UserData"].is_object()) {
          ch.isFavorite = JsonBoolOr(item["UserData"], "IsFavorite", false);
        }

        if (item.contains("Tags") && item["Tags"].is_array()) {
          for (const auto& t : item["Tags"]) {
            if (t.is_string()) {
              const std::string tagStr = t.get<std::string>();
              if (!tagStr.empty()) {
                ch.tags.push_back(tagStr);
              }
            }
          }
        }

        std::string primaryTag;
        if (item.contains("ImageTags") && item["ImageTags"].is_object()) {
          primaryTag = JsonStringOr(item["ImageTags"], "Primary");
        }
        if (primaryTag.empty()) {
          primaryTag = JsonStringOr(item, "PrimaryImageTag");
        }
        ch.iconUrl = BuildItemImageUrl(embyId, "Primary", primaryTag, token);

        outChannels.push_back(std::move(ch));
      }

      startIndex += static_cast<int>(items.size());
      if (totalCount >= 0 && startIndex >= totalCount) {
        break;
      }
      if (static_cast<int>(items.size()) < kPageSize) {
        break;
      }
    } catch (const nlohmann::json::exception& ex) {
      m_logger.Error(std::string("GetChannels JSON error: ") + ex.what());
      return false;
    }
  }

  m_logger.Info("Loaded " + std::to_string(outChannels.size()) + " channels from Emby");
  return true;
}

bool EmbyApiClient::GetPrograms(const std::vector<std::string>& channelEmbyIds,
                                std::time_t startUtc,
                                std::time_t endUtc,
                                const IdMapper& idMapper,
                                std::vector<EmbyProgram>& outPrograms) {
  outPrograms.clear();
  if (channelEmbyIds.empty() || endUtc <= startUtc) {
    return true;
  }

  auto session = m_auth.GetSession();
  if (!session) {
    if (m_auth.Authenticate() != AuthResult::Ok) {
      return false;
    }
    session = m_auth.GetSession();
  }
  if (!session) {
    return false;
  }

  const int chunkHours = std::max(1, m_config.epgChunkHours);
  const std::time_t chunkSeconds = static_cast<std::time_t>(chunkHours) * 3600;
  std::unordered_set<std::string> seenProgramIds;

  std::string channelCsv;
  for (std::size_t i = 0; i < channelEmbyIds.size(); ++i) {
    if (!channelEmbyIds[i].empty()) {
      if (!channelCsv.empty()) {
        channelCsv.push_back(',');
      }
      channelCsv += channelEmbyIds[i];
    }
  }
  if (channelCsv.empty()) {
    return true;
  }

  for (std::time_t winStart = startUtc; winStart < endUtc; winStart += chunkSeconds) {
    const std::time_t winEnd = std::min(endUtc, winStart + chunkSeconds);

    const std::string path =
        "/LiveTv/Programs?UserId=" + UrlEncode(session->userId) +
        "&ChannelIds=" + UrlEncode(channelCsv) +
        "&MinEndDate=" + UrlEncode(FormatIso8601Utc(winStart)) +
        "&MaxStartDate=" + UrlEncode(FormatIso8601Utc(winEnd)) +
        "&EnableImages=true&EnableUserData=false&EnableTotalRecordCount=false"
        "&Fields=Overview,Genres";

    const HttpResponse resp = SendAuthenticated("GET", path);
    if (!resp.IsSuccess()) {
      m_logger.Warning("GetPrograms chunk failed: HTTP " + std::to_string(resp.statusCode));
      return false;
    }

    const auto activeSession = m_auth.GetSession();
    const std::string token = activeSession ? activeSession->accessToken : session->accessToken;

    try {
      const auto j = nlohmann::json::parse(resp.body);
      if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array()) {
        return false;
      }

      for (const auto& item : j["Items"]) {
        if (!item.is_object()) {
          continue;
        }
        const std::string progId = JsonStringOr(item, "Id");
        const std::string chEmbyId = JsonStringOr(item, "ChannelId");
        if (progId.empty() || chEmbyId.empty()) {
          continue;
        }
        if (!seenProgramIds.insert(progId).second) {
          continue;
        }

        const auto chUid = idMapper.FindChannelUid(chEmbyId);
        if (!chUid.has_value()) {
          continue;
        }

        const auto startOpt = ParseIso8601Utc(JsonStringOr(item, "StartDate"));
        const auto endOpt = ParseIso8601Utc(JsonStringOr(item, "EndDate"));
        if (!startOpt.has_value() || !endOpt.has_value() || *endOpt <= *startOpt) {
          continue;
        }

        EmbyProgram prog;
        prog.embyId = progId;
        prog.uniqueBroadcastId = HashToUid(progId);
        prog.channelEmbyId = chEmbyId;
        prog.channelUniqueId = *chUid;
        prog.title = JsonStringOr(item, "Name", "Program");
        prog.episodeTitle = JsonStringOr(item, "EpisodeTitle");
        prog.originalTitle = JsonStringOr(item, "OriginalTitle");
        prog.overview = JsonStringOr(item, "Overview");
        prog.startTime = *startOpt;
        prog.endTime = *endOpt;

        prog.seasonNumber = JsonIntOr(item, "ParentIndexNumber", -1);
        prog.episodeNumber = JsonIntOr(item, "IndexNumber", -1);
        prog.year = JsonIntOr(item, "ProductionYear", 0);

        const std::string premiereDate = JsonStringOr(item, "PremiereDate");
        if (!premiereDate.empty()) {
          if (const auto airOpt = ParseIso8601Utc(premiereDate)) {
            prog.firstAired = FormatIsoDate(*airOpt);
          }
        }

        prog.isSeries = JsonBoolOr(item, "IsSeries", false);
        prog.isLive = JsonBoolOr(item, "IsLive", false);
        prog.isPremiere = JsonBoolOr(item, "IsPremiere", false);
        prog.isRepeat = JsonBoolOr(item, "IsRepeat", false);
        const bool isMovie = JsonBoolOr(item, "IsMovie", false);
        const bool isNews = JsonBoolOr(item, "IsNews", false);
        const bool isSports = JsonBoolOr(item, "IsSports", false);
        const bool isKids = JsonBoolOr(item, "IsKids", false);

        if (item.contains("Genres") && item["Genres"].is_array()) {
          for (const auto& g : item["Genres"]) {
            if (g.is_string()) {
              prog.genres.push_back(g.get<std::string>());
            }
          }
        }

        const MappedGenre mapped =
            MapEmbyGenres(prog.genres, isMovie, isNews, isSports, isKids);
        prog.genreType = mapped.genreType;
        prog.genreSubType = mapped.genreSubType;
        prog.genreDescription = mapped.genreDescription;

        if (item.contains("ImageTags") && item["ImageTags"].is_object()) {
          const std::string primaryTag = JsonStringOr(item["ImageTags"], "Primary");
          const std::string thumbTag = JsonStringOr(item["ImageTags"], "Thumb");
          if (!primaryTag.empty()) {
            prog.iconUrl = BuildItemImageUrl(progId, "Primary", primaryTag, token);
          } else if (!thumbTag.empty()) {
            prog.iconUrl = BuildItemImageUrl(progId, "Thumb", thumbTag, token);
          }
        }

        outPrograms.push_back(std::move(prog));
      }
    } catch (const nlohmann::json::exception& ex) {
      m_logger.Error(std::string("GetPrograms JSON error: ") + ex.what());
      return false;
    }
  }

  return true;
}

std::optional<EmbyPlaybackInfo> EmbyApiClient::OpenLiveStream(const std::string& channelEmbyId,
                                                              StreamMode mode) {
  if (channelEmbyId.empty()) {
    return std::nullopt;
  }

  auto session = m_auth.GetSession();
  if (!session) {
    if (m_auth.Authenticate() != AuthResult::Ok) {
      return std::nullopt;
    }
    session = m_auth.GetSession();
  }
  if (!session) {
    return std::nullopt;
  }

  const std::string path =
      "/Items/" + UrlEncode(channelEmbyId) +
      "/PlaybackInfo?UserId=" + UrlEncode(session->userId) +
      "&AutoOpenLiveStream=true&IsPlayback=true";

  nlohmann::json body = {
      {"UserId", session->userId},
      {"AutoOpenLiveStream", true},
      {"IsPlayback", true},
      {"EnableDirectPlay", true},
      {"EnableDirectStream", true},
      {"EnableTranscoding", true},
      {"AllowAudioStreamCopy", true},
      {"AllowVideoStreamCopy", true},
      {"DeviceProfile", BuildKodiDeviceProfile(mode)},
  };

  const HttpResponse resp = SendAuthenticated("POST", path, body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Error("OpenLiveStream PlaybackInfo failed: HTTP " + std::to_string(resp.statusCode));
    return std::nullopt;
  }

  const auto activeSession = m_auth.GetSession();
  const std::string token = activeSession ? activeSession->accessToken : session->accessToken;
  const std::string& baseUrl = m_auth.GetNormalizedBaseUrl();

  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object() || !j.contains("MediaSources") || !j["MediaSources"].is_array() ||
        j["MediaSources"].empty() || !j["MediaSources"][0].is_object()) {
      m_logger.Error("PlaybackInfo returned no MediaSources for channel " + channelEmbyId);
      return std::nullopt;
    }

    const auto& ms = j["MediaSources"][0];
    EmbyPlaybackInfo info;
    info.itemId = channelEmbyId;
    info.playSessionId = JsonStringOr(j, "PlaySessionId");
    info.mediaSourceId = JsonStringOr(ms, "Id", channelEmbyId);
    info.liveStreamId = JsonStringOr(ms, "LiveStreamId");
    info.container = JsonStringOr(ms, "Container", "ts");

    const std::string directUrl = JsonStringOr(ms, "DirectStreamUrl");
    const std::string transcodingUrl = JsonStringOr(ms, "TranscodingUrl");

    if (!directUrl.empty() && mode == StreamMode::DirectManaged) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, directUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
    } else if (!transcodingUrl.empty() && mode == StreamMode::DirectUrlOrHls) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, transcodingUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
    } else if (!directUrl.empty()) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, directUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
    } else if (!transcodingUrl.empty()) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, transcodingUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
    } else {
      std::string fallbackPath = "/Videos/" + UrlEncode(channelEmbyId) +
                                 "/stream.ts?Static=true&MediaSourceId=" +
                                 UrlEncode(info.mediaSourceId);
      if (!info.liveStreamId.empty()) {
        fallbackPath += "&LiveStreamId=" + UrlEncode(info.liveStreamId);
      }
      if (!info.playSessionId.empty()) {
        fallbackPath += "&PlaySessionId=" + UrlEncode(info.playSessionId);
      }
      if (!token.empty()) {
        fallbackPath += "&api_key=" + UrlEncode(token);
      }
      info.streamUrl = BuildApiUrl(baseUrl, fallbackPath);
      info.isHls = false;
    }

    return info;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("OpenLiveStream JSON error: ") + ex.what());
    return std::nullopt;
  }
}

void EmbyApiClient::ReportPlaybackStart(const EmbyPlaybackInfo& info) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PlayMethod", "DirectStream"},
      {"CanSeek", false},
      {"IsPaused", false},
      {"IsMuted", false},
      {"PositionTicks", 0},
  };
  const HttpResponse resp = SendAuthenticated("POST", "/Sessions/Playing", body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Debug("ReportPlaybackStart returned HTTP " + std::to_string(resp.statusCode));
  }
}

void EmbyApiClient::ReportPlaybackProgress(const EmbyPlaybackInfo& info, bool isPaused) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PlayMethod", "DirectStream"},
      {"EventName", isPaused ? "pause" : "timeupdate"},
      {"CanSeek", false},
      {"IsPaused", isPaused},
      {"IsMuted", false},
      {"PositionTicks", 0},
  };
  const HttpResponse resp = SendAuthenticated("POST", "/Sessions/Playing/Progress", body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Debug("ReportPlaybackProgress returned HTTP " + std::to_string(resp.statusCode));
  }
}

void EmbyApiClient::ReportPlaybackStopped(const EmbyPlaybackInfo& info) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PositionTicks", 0},
  };
  const HttpResponse resp = SendAuthenticated("POST", "/Sessions/Playing/Stopped", body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Debug("ReportPlaybackStopped returned HTTP " + std::to_string(resp.statusCode));
  }
}

void EmbyApiClient::CloseLiveStream(const std::string& liveStreamId) {
  if (liveStreamId.empty()) {
    return;
  }
  const std::string path = "/LiveStreams/Close?LiveStreamId=" + UrlEncode(liveStreamId);
  const HttpResponse resp = SendAuthenticated("POST", path);
  if (!resp.IsSuccess()) {
    m_logger.Warning("CloseLiveStream failed (HTTP " + std::to_string(resp.statusCode) + ")");
  } else {
    m_logger.Debug("Closed Emby LiveStreamId=" + liveStreamId);
  }
}

} // namespace emby

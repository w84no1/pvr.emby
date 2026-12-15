#include "core/EmbyApiClient.h"

#include "core/GenreMapper.h"
#include "core/TimeUtils.h"

#include <algorithm>
#include <array>
#include <cctype>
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

int64_t JsonInt64Or(const nlohmann::json& obj, const char* key, int64_t fallback) {
  if (!obj.contains(key) || obj[key].is_null()) {
    return fallback;
  }
  if (obj[key].is_number_integer()) {
    return obj[key].get<int64_t>();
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

bool ContainsCaseInsensitive(const std::string& haystack, const std::string& needle) {
  if (needle.empty() || haystack.size() < needle.size()) {
    return false;
  }
  const auto it = std::search(
      haystack.begin(), haystack.end(), needle.begin(), needle.end(),
      [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
      });
  return it != haystack.end();
}

bool EqualsCaseInsensitive(const std::string& a, const std::string& b) {
  return a.size() == b.size() && StartsWithCaseInsensitive(a, b);
}

std::string AppendQueryParamIfMissing(const std::string& url,
                                      const std::string& key,
                                      const std::string& value) {
  if (url.empty() || key.empty() || value.empty()) {
    return url;
  }
  if (ContainsCaseInsensitive(url, "?" + key + "=") ||
      ContainsCaseInsensitive(url, "&" + key + "=")) {
    return url;
  }
  const char sep = (url.find('?') == std::string::npos) ? '?' : '&';
  return url + sep + key + "=" + UrlEncode(value);
}

int DeriveMaxWidthForHeight(int maxHeight) {
  if (maxHeight <= 0) {
    return 0;
  }
  return (maxHeight * 16 + 8) / 9;
}

std::string AppendApiKeyIfMissing(const std::string& url, const std::string& token) {
  if (url.empty() || token.empty()) {
    return url;
  }
  if (url.find("api_key=") != std::string::npos || url.find("X-Emby-Token=") != std::string::npos) {
    return url;
  }
  return AppendQueryParamIfMissing(url, "api_key", token);
}

nlohmann::json BuildDeviceProfile(const EmbyConfig& config, bool wantHls) {
  const bool transcode = config.transcodingEnabled;
  const int64_t maxBitrate =
      transcode ? static_cast<int64_t>(std::clamp(config.transcodeMaxBitrateMbps, 1, 120)) * 1000000LL
                : 120000000LL;
  const std::string videoCodec =
      transcode ? (config.transcodeVideoCodec == "hevc" ? "hevc" : "h264")
                : (wantHls ? "h264,hevc" : "h264,hevc,mpeg2video");
  const std::string audioCodec =
      (transcode && config.transcodeAudioCodec != "copy" && !config.transcodeAudioCodec.empty())
          ? config.transcodeAudioCodec
          : "aac,ac3,eac3,mp2,mp3";

  nlohmann::json transcodingProfile = {
      {"Container", "ts"},
      {"Type", "Video"},
      {"VideoCodec", videoCodec},
      {"AudioCodec", audioCodec},
      {"Protocol", wantHls ? "hls" : "http"},
      {"Context", "Streaming"},
      {"CopyTimestamps", true},
  };

  nlohmann::json codecProfiles = nlohmann::json::array();
  if (transcode && config.transcodeMaxHeight > 0) {
    const int maxWidth = DeriveMaxWidthForHeight(config.transcodeMaxHeight);
    codecProfiles.push_back({
        {"Type", "Video"},
        {"Conditions",
         nlohmann::json::array({
             {{"Condition", "LessThanEqual"},
              {"Property", "Height"},
              {"Value", std::to_string(config.transcodeMaxHeight)},
              {"IsRequired", true}},
             {{"Condition", "LessThanEqual"},
              {"Property", "Width"},
              {"Value", std::to_string(maxWidth)},
              {"IsRequired", true}},
         })},
    });
  }

  nlohmann::json directPlayProfiles = nlohmann::json::array();
  if (!transcode && !wantHls) {
    directPlayProfiles = nlohmann::json::array({
        {{"Container", "ts,mpegts,mkv,mp4"},
         {"Type", "Video"},
         {"VideoCodec", "h264,hevc,mpeg2video,vc1,vp9,av1"},
         {"AudioCodec", "aac,ac3,eac3,mp2,mp3,dts,pcm_s16le"}},
        {{"Container", "mp3,aac,flac,ogg,ts"}, {"Type", "Audio"}},
    });
  }

  return nlohmann::json{
      {"Name", "Kodi PVR Emby"},
      {"MaxStreamingBitrate", maxBitrate},
      {"MaxStaticBitrate", maxBitrate},
      {"DirectPlayProfiles", directPlayProfiles},
      {"TranscodingProfiles", nlohmann::json::array({transcodingProfile})},
      {"ContainerProfiles", nlohmann::json::array()},
      {"CodecProfiles", codecProfiles},
      {"SubtitleProfiles", nlohmann::json::array()},
  };
}

constexpr std::array<const char*, 7> kWeekdayNames = {
    "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"};

unsigned int EmbyDaysToMask(const nlohmann::json& daysArr) {
  if (!daysArr.is_array()) {
    return 0;
  }
  unsigned int mask = 0;
  for (const auto& entry : daysArr) {
    if (!entry.is_string()) {
      continue;
    }
    const std::string day = entry.get<std::string>();
    for (std::size_t i = 0; i < kWeekdayNames.size(); ++i) {
      if (day == kWeekdayNames[i]) {
        mask |= (1u << i);
        break;
      }
    }
  }
  return mask;
}

nlohmann::json MaskToEmbyDays(unsigned int mask) {
  nlohmann::json arr = nlohmann::json::array();
  if (mask == 0) {
    return arr;
  }
  for (std::size_t i = 0; i < kWeekdayNames.size(); ++i) {
    if ((mask & (1u << i)) != 0u) {
      arr.push_back(kWeekdayNames[i]);
    }
  }
  return arr;
}

EmbyTimerStatus ParseTimerStatus(const std::string& s) {
  if (s == "InProgress") {
    return EmbyTimerStatus::InProgress;
  }
  if (s == "Completed") {
    return EmbyTimerStatus::Completed;
  }
  if (s == "Cancelled") {
    return EmbyTimerStatus::Cancelled;
  }
  if (s == "ConflictedOk") {
    return EmbyTimerStatus::ConflictedOk;
  }
  if (s == "ConflictedNotOk") {
    return EmbyTimerStatus::ConflictedNotOk;
  }
  if (s == "Error") {
    return EmbyTimerStatus::Error;
  }
  return EmbyTimerStatus::New;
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
        "&EnableImages=true&EnableUserData=true&Fields=Tags,TagItems,ChannelInfo"
        "&AddCurrentProgram=false&StartIndex=" +
        std::to_string(startIndex) + "&Limit=" + std::to_string(kPageSize);

    const HttpResponse resp = SendAuthenticated("GET", path);
    if (!resp.IsSuccess()) {
      m_logger.Error("GetChannels failed: HTTP " + std::to_string(resp.statusCode));
      return false;
    }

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

        std::unordered_set<std::string> seenTags;
        auto addTag = [&](const nlohmann::json& entry) {
          std::string tagStr;
          if (entry.is_string()) {
            tagStr = entry.get<std::string>();
          } else if (entry.is_object()) {
            tagStr = JsonStringOr(entry, "Name");
          }
          if (!tagStr.empty() && seenTags.insert(tagStr).second) {
            ch.tags.push_back(std::move(tagStr));
          }
        };
        if (item.contains("Tags") && item["Tags"].is_array()) {
          for (const auto& t : item["Tags"]) {
            addTag(t);
          }
        }
        if (item.contains("TagItems") && item["TagItems"].is_array()) {
          for (const auto& t : item["TagItems"]) {
            addTag(t);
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
                                IdMapper& idMapper,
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
        prog.uniqueBroadcastId = idMapper.RegisterProgramId(progId);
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

std::optional<EmbyPlaybackInfo> EmbyApiClient::RequestPlaybackInfo(
    const std::string& itemId,
    bool isLiveChannel,
    bool autoOpenLiveStream,
    bool wantHls,
    bool isInProgressRecording) {
  if (itemId.empty()) {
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

  const bool forceServerRemuxOrTranscode =
      m_config.transcodingEnabled || (isLiveChannel && wantHls);
  const bool allowVideoCopy = !m_config.transcodingEnabled;
  const bool allowAudioCopy =
      !m_config.transcodingEnabled || (m_config.transcodeAudioCodec == "copy");

  const int64_t maxBitrate =
      m_config.transcodingEnabled
          ? static_cast<int64_t>(std::clamp(m_config.transcodeMaxBitrateMbps, 1, 120)) * 1000000LL
          : 0LL;

  std::string path = "/Items/" + UrlEncode(itemId) + "/PlaybackInfo?UserId=" +
                     UrlEncode(session->userId) + "&IsPlayback=true";
  if (autoOpenLiveStream) {
    path += "&AutoOpenLiveStream=true";
  }
  if (!isLiveChannel) {
    path += "&StartTimeTicks=0";
  }
  if (m_config.transcodingEnabled) {
    path += "&MaxStreamingBitrate=" + std::to_string(maxBitrate);
  }

  nlohmann::json body = {
      {"UserId", session->userId},
      {"AutoOpenLiveStream", autoOpenLiveStream},
      {"IsPlayback", true},
      {"EnableDirectPlay", !forceServerRemuxOrTranscode},
      {"EnableDirectStream", !forceServerRemuxOrTranscode},
      {"EnableTranscoding", true},
      {"AllowAudioStreamCopy", allowAudioCopy},
      {"AllowVideoStreamCopy", allowVideoCopy},
      {"DeviceProfile", BuildDeviceProfile(m_config, wantHls)},
  };
  if (!isLiveChannel) {
    body["StartTimeTicks"] = 0;
  }
  if (m_config.transcodingEnabled) {
    body["MaxStreamingBitrate"] = maxBitrate;
  }

  const HttpResponse resp = SendAuthenticated("POST", path, body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Error("PlaybackInfo failed for item " + itemId + ": HTTP " +
                   std::to_string(resp.statusCode));
    return std::nullopt;
  }

  const auto activeSession = m_auth.GetSession();
  const std::string token = activeSession ? activeSession->accessToken : session->accessToken;
  const std::string& baseUrl = m_auth.GetNormalizedBaseUrl();

  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object() || !j.contains("MediaSources") || !j["MediaSources"].is_array() ||
        j["MediaSources"].empty() || !j["MediaSources"][0].is_object()) {
      m_logger.Error("PlaybackInfo returned no MediaSources for item " + itemId);
      return std::nullopt;
    }

    const auto& ms = j["MediaSources"][0];
    EmbyPlaybackInfo info;
    info.itemId = itemId;
    info.playSessionId = JsonStringOr(j, "PlaySessionId");
    info.mediaSourceId = JsonStringOr(ms, "Id", itemId);
    info.liveStreamId = JsonStringOr(ms, "LiveStreamId");
    info.container = JsonStringOr(ms, "Container", "ts");
    info.isInProgressRecording = isInProgressRecording;
    info.fileSizeBytes = JsonInt64Or(ms, "Size", -1);
    const int64_t rtTicks = JsonInt64Or(ms, "RunTimeTicks", 0);
    if (rtTicks > 0) {
      info.durationSec = static_cast<int>(rtTicks / 10000000LL);
    }

    const std::string directUrl = JsonStringOr(ms, "DirectStreamUrl");
    std::string transcodingUrl = JsonStringOr(ms, "TranscodingUrl");
    if (!transcodingUrl.empty() && m_config.transcodingEnabled) {
      if (m_config.transcodeMaxHeight > 0) {
        const int maxWidth = DeriveMaxWidthForHeight(m_config.transcodeMaxHeight);
        transcodingUrl =
            AppendQueryParamIfMissing(transcodingUrl, "MaxWidth", std::to_string(maxWidth));
        transcodingUrl = AppendQueryParamIfMissing(
            transcodingUrl, "MaxHeight", std::to_string(m_config.transcodeMaxHeight));
      }
      transcodingUrl = AppendQueryParamIfMissing(
          transcodingUrl, "VideoBitrate",
          std::to_string(std::clamp(m_config.transcodeMaxBitrateMbps, 1, 120) * 1000000));
    }
    if (!transcodingUrl.empty() && !isLiveChannel) {
      transcodingUrl = AppendQueryParamIfMissing(transcodingUrl, "StartTimeTicks", "0");
    }

    const bool preferTranscodingUrl = forceServerRemuxOrTranscode || wantHls;
    if (preferTranscodingUrl && !transcodingUrl.empty()) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, transcodingUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
      info.isTranscoding = m_config.transcodingEnabled;
      if (info.isHls) {
        info.container = "hls";
      } else if (ContainsCaseInsensitive(transcodingUrl, "stream.ts")) {
        info.container = "ts";
      }
    } else if (!directUrl.empty()) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, directUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
      info.isTranscoding = false;
    } else if (!transcodingUrl.empty()) {
      info.streamUrl = AppendApiKeyIfMissing(ResolveUrl(baseUrl, transcodingUrl), token);
      info.isHls = (info.streamUrl.find(".m3u8") != std::string::npos);
      info.isTranscoding = m_config.transcodingEnabled;
      if (info.isHls) {
        info.container = "hls";
      } else if (ContainsCaseInsensitive(transcodingUrl, "stream.ts")) {
        info.container = "ts";
      }
    } else {
      std::string fallbackPath;
      if (isLiveChannel) {
        fallbackPath = "/Videos/" + UrlEncode(itemId) +
                       "/stream.ts?Static=true&MediaSourceId=" + UrlEncode(info.mediaSourceId);
      } else {
        fallbackPath = "/Videos/" + UrlEncode(itemId) +
                       "/stream?Static=true&MediaSourceId=" + UrlEncode(info.mediaSourceId);
      }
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
      info.isTranscoding = false;
    }

    return info;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("PlaybackInfo JSON error: ") + ex.what());
    return std::nullopt;
  }
}

std::optional<EmbyPlaybackInfo> EmbyApiClient::OpenLiveStream(const std::string& channelEmbyId,
                                                              StreamMode mode) {
  const bool wantHls =
      (mode == StreamMode::DirectUrlOrHls) || (m_config.timeshiftMode == TimeshiftMode::ServerBuffer);
  return RequestPlaybackInfo(channelEmbyId, /*isLiveChannel=*/true,
                             /*autoOpenLiveStream=*/true, wantHls,
                             /*isInProgressRecording=*/false);
}

std::optional<EmbyPlaybackInfo> EmbyApiClient::OpenRecordingPlayback(
    const std::string& recordingEmbyId, bool isInProgress, bool forceHls) {
  const bool wantHls = m_config.transcodingEnabled || forceHls;
  return RequestPlaybackInfo(recordingEmbyId, /*isLiveChannel=*/false,
                             /*autoOpenLiveStream=*/false, wantHls, isInProgress);
}

void EmbyApiClient::ReportPlaybackStart(const EmbyPlaybackInfo& info, int64_t positionTicks) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PlayMethod", info.isTranscoding ? "Transcode" : "DirectStream"},
      {"CanSeek", !info.liveStreamId.empty() ? false : true},
      {"IsPaused", false},
      {"IsMuted", false},
      {"PositionTicks", std::max<int64_t>(0, positionTicks)},
  };
  const HttpResponse resp = SendAuthenticated("POST", "/Sessions/Playing", body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Debug("ReportPlaybackStart returned HTTP " + std::to_string(resp.statusCode));
  }
}

void EmbyApiClient::ReportPlaybackProgress(const EmbyPlaybackInfo& info,
                                           bool isPaused,
                                           int64_t positionTicks) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PlayMethod", info.isTranscoding ? "Transcode" : "DirectStream"},
      {"EventName", isPaused ? "pause" : "timeupdate"},
      {"CanSeek", !info.liveStreamId.empty() ? false : true},
      {"IsPaused", isPaused},
      {"IsMuted", false},
      {"PositionTicks", std::max<int64_t>(0, positionTicks)},
  };
  const HttpResponse resp = SendAuthenticated("POST", "/Sessions/Playing/Progress", body.dump());
  if (!resp.IsSuccess()) {
    m_logger.Debug("ReportPlaybackProgress returned HTTP " + std::to_string(resp.statusCode));
  }
}

void EmbyApiClient::ReportPlaybackStopped(const EmbyPlaybackInfo& info, int64_t positionTicks) {
  if (info.itemId.empty()) {
    return;
  }
  nlohmann::json body = {
      {"ItemId", info.itemId},
      {"MediaSourceId", info.mediaSourceId},
      {"LiveStreamId", info.liveStreamId},
      {"PlaySessionId", info.playSessionId},
      {"PositionTicks", std::max<int64_t>(0, positionTicks)},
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

void EmbyApiClient::StopActiveEncoding(const std::string& playSessionId) {
  if (playSessionId.empty() && m_config.deviceId.empty()) {
    return;
  }
  std::string path = "/Videos/ActiveEncodings?DeviceId=" + UrlEncode(m_config.deviceId);
  if (!playSessionId.empty()) {
    path += "&PlaySessionId=" + UrlEncode(playSessionId);
  }
  const HttpResponse resp = SendAuthenticated("DELETE", path);
  if (!resp.IsSuccess()) {
    m_logger.Debug("StopActiveEncoding returned HTTP " + std::to_string(resp.statusCode));
  } else {
    m_logger.Debug("Stopped Emby active encoding session=" + playSessionId);
  }
}

bool EmbyApiClient::ParseRecordingItem(const void* jsonObjPtr,
                                         const IdMapper& idMapper,
                                         const std::string& token,
                                         EmbyRecording& outRec) const {
  const auto& item = *static_cast<const nlohmann::json*>(jsonObjPtr);
  if (!item.is_object()) {
    return false;
  }

  const std::string recId = JsonStringOr(item, "Id");
  if (recId.empty()) {
    return false;
  }

  EmbyRecording rec;
  rec.embyId = recId;
  rec.seriesName = JsonStringOr(item, "SeriesName");
  rec.episodeTitle = JsonStringOr(item, "EpisodeTitle");
  rec.title = JsonStringOr(item, "Name", "Recording");
  rec.overview = JsonStringOr(item, "Overview");

  rec.channelEmbyId = JsonStringOr(item, "ChannelId");
  if (!rec.channelEmbyId.empty()) {
    if (const auto chUid = idMapper.FindChannelUid(rec.channelEmbyId)) {
      rec.channelUniqueId = static_cast<int>(*chUid);
    }
  }
  rec.channelName = JsonStringOr(item, "ChannelName");
  rec.isRadio = (JsonStringOr(item, "ChannelType", "TV") == "Radio");

  if (const auto startOpt = ParseIso8601Utc(JsonStringOr(item, "StartDate"))) {
    rec.startTime = *startOpt;
  } else if (const auto createdOpt = ParseIso8601Utc(JsonStringOr(item, "DateCreated"))) {
    rec.startTime = *createdOpt;
  } else if (const auto premOpt = ParseIso8601Utc(JsonStringOr(item, "PremiereDate"))) {
    rec.startTime = *premOpt;
  }

  const int64_t runtimeTicks = JsonInt64Or(item, "RunTimeTicks", 0);
  if (runtimeTicks > 0) {
    rec.durationSec = static_cast<int>(runtimeTicks / 10000000LL);
  } else if (rec.startTime > 0) {
    if (const auto endOpt = ParseIso8601Utc(JsonStringOr(item, "EndDate"))) {
      if (*endOpt > rec.startTime) {
        rec.durationSec = static_cast<int>(*endOpt - rec.startTime);
      }
    }
  }

  rec.seasonNumber = JsonIntOr(item, "ParentIndexNumber", -1);
  rec.episodeNumber = JsonIntOr(item, "IndexNumber", -1);
  rec.year = JsonIntOr(item, "ProductionYear", 0);

  const std::string premiereDate = JsonStringOr(item, "PremiereDate");
  if (!premiereDate.empty()) {
    if (const auto airOpt = ParseIso8601Utc(premiereDate)) {
      rec.firstAired = FormatIsoDate(*airOpt);
    }
  }

  const std::string status = JsonStringOr(item, "Status");
  rec.isInProgress = (status == "InProgress") || JsonBoolOr(item, "IsInProgress", false);
  rec.isSeries = JsonBoolOr(item, "IsSeries", !rec.seriesName.empty());
  rec.isLive = JsonBoolOr(item, "IsLive", false);
  rec.isPremiere = JsonBoolOr(item, "IsPremiere", false);

  std::vector<std::string> genres;
  if (item.contains("Genres") && item["Genres"].is_array()) {
    for (const auto& g : item["Genres"]) {
      if (g.is_string()) {
        genres.push_back(g.get<std::string>());
      }
    }
  }
  const MappedGenre mapped = MapEmbyGenres(
      genres, JsonBoolOr(item, "IsMovie", false), JsonBoolOr(item, "IsNews", false),
      JsonBoolOr(item, "IsSports", false), JsonBoolOr(item, "IsKids", false));
  rec.genreType = mapped.genreType;
  rec.genreSubType = mapped.genreSubType;
  rec.genreDescription = mapped.genreDescription;

  if (item.contains("UserData") && item["UserData"].is_object()) {
    const auto& ud = item["UserData"];
    rec.playCount = JsonIntOr(ud, "PlayCount", 0);
    if (rec.playCount == 0 && JsonBoolOr(ud, "Played", false)) {
      rec.playCount = 1;
    }
    const int64_t posTicks = JsonInt64Or(ud, "PlaybackPositionTicks", 0);
    if (posTicks > 0) {
      rec.lastPlayedPositionSec = static_cast<int>(posTicks / 10000000LL);
    }
  }

  if (item.contains("MediaSources") && item["MediaSources"].is_array() &&
      !item["MediaSources"].empty() && item["MediaSources"][0].is_object()) {
    rec.sizeInBytes = JsonInt64Or(item["MediaSources"][0], "Size", -1);
  }

  if (item.contains("ImageTags") && item["ImageTags"].is_object()) {
    const std::string primaryTag = JsonStringOr(item["ImageTags"], "Primary");
    const std::string thumbTag = JsonStringOr(item["ImageTags"], "Thumb");
    if (!primaryTag.empty()) {
      rec.iconUrl = BuildItemImageUrl(recId, "Primary", primaryTag, token);
    }
    if (!thumbTag.empty()) {
      rec.thumbnailUrl = BuildItemImageUrl(recId, "Thumb", thumbTag, token);
    } else {
      rec.thumbnailUrl = rec.iconUrl;
    }
  }
  if (item.contains("BackdropImageTags") && item["BackdropImageTags"].is_array() &&
      !item["BackdropImageTags"].empty() && item["BackdropImageTags"][0].is_string()) {
    rec.fanartUrl =
        BuildItemImageUrl(recId, "Backdrop", item["BackdropImageTags"][0].get<std::string>(), token);
  }

  outRec = std::move(rec);
  return true;
}

std::vector<std::string> EmbyApiClient::DiscoverRecordingFolderIds(const std::string& userId) {
  std::vector<std::string> folderIds;
  std::unordered_set<std::string> seen;
  auto addId = [&](const std::string& id) {
    if (!id.empty() && seen.insert(id).second) {
      folderIds.push_back(id);
    }
  };

  // 1. LiveTv/Recordings/Folders (populated on older Emby versions / active DVR)
  const HttpResponse foldersResp =
      SendAuthenticated("GET", "/LiveTv/Recordings/Folders?UserId=" + UrlEncode(userId));
  if (foldersResp.IsSuccess()) {
    try {
      const auto j = nlohmann::json::parse(foldersResp.body);
      if (j.is_object() && j.contains("Items") && j["Items"].is_array()) {
        for (const auto& item : j["Items"]) {
          if (item.is_object()) {
            addId(JsonStringOr(item, "Id"));
          }
        }
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  // 2. Library/VirtualFolders (Emby 4.8+ stores Live TV recordings in a library view)
  const HttpResponse vfResp = SendAuthenticated("GET", "/Library/VirtualFolders");
  if (vfResp.IsSuccess()) {
    try {
      const auto j = nlohmann::json::parse(vfResp.body);
      if (j.is_array()) {
        for (const auto& vf : j) {
          if (!vf.is_object()) {
            continue;
          }
          const std::string name = JsonStringOr(vf, "Name");
          const std::string ctype = JsonStringOr(vf, "CollectionType");
          bool isRecFolder = EqualsCaseInsensitive(name, "Recordings") ||
                             EqualsCaseInsensitive(ctype, "recordings");
          if (!isRecFolder && vf.contains("Locations") && vf["Locations"].is_array()) {
            for (const auto& loc : vf["Locations"]) {
              if (loc.is_string()) {
                const std::string s = loc.get<std::string>();
                if (ContainsCaseInsensitive(s, "livetv/recordings") ||
                    ContainsCaseInsensitive(s, "livetv\\recordings")) {
                  isRecFolder = true;
                  break;
                }
              }
            }
          }
          if (isRecFolder) {
            addId(JsonStringOr(vf, "ItemId"));
          }
        }
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  // 3. Users/{Id}/Views (works even for non-admin accounts)
  const HttpResponse viewsResp = SendAuthenticated("GET", "/Users/" + UrlEncode(userId) + "/Views");
  if (viewsResp.IsSuccess()) {
    try {
      const auto j = nlohmann::json::parse(viewsResp.body);
      if (j.is_object() && j.contains("Items") && j["Items"].is_array()) {
        for (const auto& view : j["Items"]) {
          if (!view.is_object()) {
            continue;
          }
          const std::string name = JsonStringOr(view, "Name");
          const std::string ctype = JsonStringOr(view, "CollectionType");
          if (EqualsCaseInsensitive(name, "Recordings") ||
              EqualsCaseInsensitive(ctype, "recordings")) {
            addId(JsonStringOr(view, "Id"));
          }
        }
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  return folderIds;
}

bool EmbyApiClient::GetRecordings(const IdMapper& idMapper,
                                  std::vector<EmbyRecording>& outRecordings) {
  outRecordings.clear();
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
  std::unordered_set<std::string> seenRecordingIds;
  bool anySuccess = false;

  auto fetchPaged = [&](const std::string& pathPrefix) -> bool {
    int startIndex = 0;
    int totalCount = -1;
    while (true) {
      const std::string sep = (pathPrefix.find('?') == std::string::npos) ? "?" : "&";
      const std::string path = pathPrefix + sep + "StartIndex=" + std::to_string(startIndex) +
                               "&Limit=" + std::to_string(kPageSize);
      const HttpResponse resp = SendAuthenticated("GET", path);
      if (!resp.IsSuccess()) {
        m_logger.Debug("Recordings query '" + pathPrefix + "' failed: HTTP " +
                       std::to_string(resp.statusCode));
        return false;
      }

      const auto activeSession = m_auth.GetSession();
      const std::string token = activeSession ? activeSession->accessToken : session->accessToken;

      try {
        const auto j = nlohmann::json::parse(resp.body);
        if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array()) {
          return false;
        }
        anySuccess = true;
        if (totalCount < 0) {
          totalCount = JsonIntOr(j, "TotalRecordCount", -1);
        }
        const auto& items = j["Items"];
        if (items.empty()) {
          break;
        }
        for (const auto& item : items) {
          EmbyRecording rec;
          if (ParseRecordingItem(&item, idMapper, token, rec) &&
              seenRecordingIds.insert(rec.embyId).second) {
            outRecordings.push_back(std::move(rec));
          }
        }
        startIndex += static_cast<int>(items.size());
        if (totalCount >= 0 && startIndex >= totalCount) {
          break;
        }
        if (static_cast<int>(items.size()) < kPageSize) {
          break;
        }
      } catch (const nlohmann::json::exception& ex) {
        m_logger.Error(std::string("GetRecordings JSON error: ") + ex.what());
        return false;
      }
    }
    return true;
  };

  fetchPaged("/LiveTv/Recordings?UserId=" + UrlEncode(session->userId) +
             "&Fields=Overview,Genres,MediaSources,ChannelInfo,DateCreated"
             "&EnableImages=true&EnableUserData=true");

  for (const auto& folderId : DiscoverRecordingFolderIds(session->userId)) {
    fetchPaged("/Users/" + UrlEncode(session->userId) + "/Items?ParentId=" + UrlEncode(folderId) +
               "&Recursive=true&MediaTypes=Video"
               "&Fields=Overview,Genres,MediaSources,ChannelInfo,DateCreated"
               "&EnableImages=true&EnableUserData=true");
  }

  m_logger.Info("Loaded " + std::to_string(outRecordings.size()) + " recordings from Emby");
  return anySuccess;
}

std::optional<EmbyRecording> EmbyApiClient::GetRecording(const std::string& recordingId,
                                                         const IdMapper& idMapper) {
  if (recordingId.empty()) {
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

  const std::array<std::string, 2> paths = {
      "/Users/" + UrlEncode(session->userId) + "/Items/" + UrlEncode(recordingId) +
          "?Fields=Overview,Genres,MediaSources,ChannelInfo,DateCreated",
      "/LiveTv/Recordings/" + UrlEncode(recordingId) +
          "?UserId=" + UrlEncode(session->userId) + "&Fields=MediaSources",
  };

  for (const auto& path : paths) {
    const HttpResponse resp = SendAuthenticated("GET", path);
    if (!resp.IsSuccess()) {
      continue;
    }

    const auto activeSession = m_auth.GetSession();
    const std::string token = activeSession ? activeSession->accessToken : session->accessToken;

    try {
      const auto j = nlohmann::json::parse(resp.body);
      EmbyRecording rec;
      if (ParseRecordingItem(&j, idMapper, token, rec)) {
        return rec;
      }
    } catch (const nlohmann::json::exception&) {
    }
  }
  return std::nullopt;
}

bool EmbyApiClient::DeleteRecording(const std::string& recordingId) {
  if (recordingId.empty()) {
    return false;
  }
  HttpResponse resp =
      SendAuthenticated("DELETE", "/LiveTv/Recordings/" + UrlEncode(recordingId));
  if (!resp.IsSuccess()) {
    resp = SendAuthenticated("DELETE", "/Items/" + UrlEncode(recordingId));
  }
  if (!resp.IsSuccess()) {
    m_logger.Warning("DeleteRecording failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::SetRecordingPlayed(const std::string& recordingId, bool played) {
  if (recordingId.empty()) {
    return false;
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

  const std::string path =
      "/Users/" + UrlEncode(session->userId) + "/PlayedItems/" + UrlEncode(recordingId);
  const HttpResponse resp = SendAuthenticated(played ? "POST" : "DELETE", path);
  if (!resp.IsSuccess()) {
    m_logger.Debug("SetRecordingPlayed failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::SetRecordingResumePosition(const std::string& recordingId, int positionSec) {
  if (recordingId.empty()) {
    return false;
  }
  EmbyPlaybackInfo info;
  info.itemId = recordingId;
  const int64_t ticks = static_cast<int64_t>(std::max(0, positionSec)) * 10000000LL;
  ReportPlaybackStopped(info, ticks);
  return true;
}

bool EmbyApiClient::GetTimers(const IdMapper& idMapper, std::vector<EmbyTimer>& outTimers) {
  outTimers.clear();
  const HttpResponse resp = SendAuthenticated("GET", "/LiveTv/Timers");
  if (!resp.IsSuccess()) {
    m_logger.Warning("GetTimers failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }

  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array()) {
      return false;
    }

    for (const auto& item : j["Items"]) {
      if (!item.is_object()) {
        continue;
      }
      const std::string id = JsonStringOr(item, "Id");
      if (id.empty()) {
        continue;
      }

      EmbyTimer t;
      t.embyId = id;
      t.clientIndex = TimerUidFromEmbyId(id);
      t.seriesTimerEmbyId = JsonStringOr(item, "SeriesTimerId");
      t.parentClientIndex = SeriesTimerUidFromEmbyId(t.seriesTimerEmbyId);
      t.programEmbyId = JsonStringOr(item, "ProgramId");
      t.epgUid = t.programEmbyId.empty() ? 0u : HashToUid(t.programEmbyId);
      t.channelEmbyId = JsonStringOr(item, "ChannelId");
      if (!t.channelEmbyId.empty()) {
        if (const auto chUid = idMapper.FindChannelUid(t.channelEmbyId)) {
          t.channelUniqueId = static_cast<int>(*chUid);
        }
      }
      t.title = JsonStringOr(item, "Name", "Scheduled Recording");
      t.summary = JsonStringOr(item, "Overview");
      if (const auto sOpt = ParseIso8601Utc(JsonStringOr(item, "StartDate"))) {
        t.startTime = *sOpt;
      }
      if (const auto eOpt = ParseIso8601Utc(JsonStringOr(item, "EndDate"))) {
        t.endTime = *eOpt;
      }
      t.prePaddingSec = JsonIntOr(item, "PrePaddingSeconds", 0);
      t.postPaddingSec = JsonIntOr(item, "PostPaddingSeconds", 0);
      t.status = ParseTimerStatus(JsonStringOr(item, "Status", "New"));
      t.priority = JsonIntOr(item, "Priority", 0);
      t.keepUntil = JsonStringOr(item, "KeepUntil", "UntilDeleted");

      outTimers.push_back(std::move(t));
    }
    return true;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("GetTimers JSON error: ") + ex.what());
    return false;
  }
}

bool EmbyApiClient::GetSeriesTimers(const IdMapper& idMapper,
                                    std::vector<EmbySeriesTimer>& outSeriesTimers) {
  outSeriesTimers.clear();
  const HttpResponse resp = SendAuthenticated("GET", "/LiveTv/SeriesTimers");
  if (!resp.IsSuccess()) {
    m_logger.Warning("GetSeriesTimers failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }

  try {
    const auto j = nlohmann::json::parse(resp.body);
    if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array()) {
      return false;
    }

    for (const auto& item : j["Items"]) {
      if (!item.is_object()) {
        continue;
      }
      const std::string id = JsonStringOr(item, "Id");
      if (id.empty()) {
        continue;
      }

      EmbySeriesTimer st;
      st.embyId = id;
      st.clientIndex = SeriesTimerUidFromEmbyId(id);
      st.channelEmbyId = JsonStringOr(item, "ChannelId");
      st.recordAnyChannel = JsonBoolOr(item, "RecordAnyChannel", false);
      if (st.recordAnyChannel || st.channelEmbyId.empty()) {
        st.channelUniqueId = -1;
      } else if (const auto chUid = idMapper.FindChannelUid(st.channelEmbyId)) {
        st.channelUniqueId = static_cast<int>(*chUid);
      }
      st.title = JsonStringOr(item, "Name", "Series Recording");
      st.summary = JsonStringOr(item, "Overview");
      if (const auto sOpt = ParseIso8601Utc(JsonStringOr(item, "StartDate"))) {
        st.startTime = *sOpt;
      }
      if (const auto eOpt = ParseIso8601Utc(JsonStringOr(item, "EndDate"))) {
        st.endTime = *eOpt;
      }
      st.recordAnyTime = JsonBoolOr(item, "RecordAnyTime", true);
      st.recordNewOnly = JsonBoolOr(item, "RecordNewOnly", false);
      if (item.contains("Days")) {
        st.weekdaysMask = EmbyDaysToMask(item["Days"]);
      }
      st.prePaddingSec = JsonIntOr(item, "PrePaddingSeconds", 0);
      st.postPaddingSec = JsonIntOr(item, "PostPaddingSeconds", 0);
      st.keepUpTo = JsonIntOr(item, "KeepUpTo", 0);
      st.priority = JsonIntOr(item, "Priority", 0);
      st.programEmbyId = JsonStringOr(item, "ProgramId");

      outSeriesTimers.push_back(std::move(st));
    }
    return true;
  } catch (const nlohmann::json::exception& ex) {
    m_logger.Error(std::string("GetSeriesTimers JSON error: ") + ex.what());
    return false;
  }
}

bool EmbyApiClient::AddOneShotTimer(const EmbyTimer& timer) {
  std::string defPath = "/LiveTv/Timers/Defaults";
  if (!timer.programEmbyId.empty()) {
    defPath += "?ProgramId=" + UrlEncode(timer.programEmbyId);
  }

  nlohmann::json payload = nlohmann::json::object();
  const HttpResponse defResp = SendAuthenticated("GET", defPath);
  if (defResp.IsSuccess()) {
    try {
      auto parsed = nlohmann::json::parse(defResp.body);
      if (parsed.is_object()) {
        payload = std::move(parsed);
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  if (!timer.channelEmbyId.empty()) {
    payload["ChannelId"] = timer.channelEmbyId;
  }
  if (!timer.programEmbyId.empty()) {
    payload["ProgramId"] = timer.programEmbyId;
  }
  if (!timer.title.empty()) {
    payload["Name"] = timer.title;
  }
  if (!timer.summary.empty()) {
    payload["Overview"] = timer.summary;
  }
  if (timer.startTime > 0) {
    payload["StartDate"] = FormatIso8601Utc(timer.startTime);
  }
  if (timer.endTime > timer.startTime) {
    payload["EndDate"] = FormatIso8601Utc(timer.endTime);
  }
  if (timer.prePaddingSec >= 0) {
    payload["PrePaddingSeconds"] = timer.prePaddingSec;
  }
  if (timer.postPaddingSec >= 0) {
    payload["PostPaddingSeconds"] = timer.postPaddingSec;
  }
  payload["Priority"] = timer.priority;

  const HttpResponse resp = SendAuthenticated("POST", "/LiveTv/Timers", payload.dump());
  if (!resp.IsSuccess()) {
    m_logger.Warning("AddOneShotTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::UpdateOneShotTimer(const EmbyTimer& timer) {
  if (timer.embyId.empty()) {
    return false;
  }
  const std::string path = "/LiveTv/Timers/" + UrlEncode(timer.embyId);
  nlohmann::json payload = nlohmann::json::object();
  const HttpResponse getResp = SendAuthenticated("GET", path);
  if (getResp.IsSuccess()) {
    try {
      auto parsed = nlohmann::json::parse(getResp.body);
      if (parsed.is_object()) {
        payload = std::move(parsed);
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  payload["Id"] = timer.embyId;
  if (!timer.channelEmbyId.empty()) {
    payload["ChannelId"] = timer.channelEmbyId;
  }
  if (!timer.title.empty()) {
    payload["Name"] = timer.title;
  }
  if (timer.startTime > 0) {
    payload["StartDate"] = FormatIso8601Utc(timer.startTime);
  }
  if (timer.endTime > timer.startTime) {
    payload["EndDate"] = FormatIso8601Utc(timer.endTime);
  }
  if (timer.prePaddingSec >= 0) {
    payload["PrePaddingSeconds"] = timer.prePaddingSec;
  }
  if (timer.postPaddingSec >= 0) {
    payload["PostPaddingSeconds"] = timer.postPaddingSec;
  }
  payload["Priority"] = timer.priority;

  const HttpResponse resp = SendAuthenticated("POST", path, payload.dump());
  if (!resp.IsSuccess()) {
    m_logger.Warning("UpdateOneShotTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::DeleteOneShotTimer(const std::string& embyTimerId) {
  if (embyTimerId.empty()) {
    return false;
  }
  const HttpResponse resp =
      SendAuthenticated("DELETE", "/LiveTv/Timers/" + UrlEncode(embyTimerId));
  if (!resp.IsSuccess()) {
    m_logger.Warning("DeleteOneShotTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::AddSeriesTimer(const EmbySeriesTimer& rule) {
  nlohmann::json payload = nlohmann::json::object();
  std::string defPath = "/LiveTv/Timers/Defaults";
  if (!rule.programEmbyId.empty()) {
    defPath += "?ProgramId=" + UrlEncode(rule.programEmbyId);
  }
  const HttpResponse defResp = SendAuthenticated("GET", defPath);
  if (defResp.IsSuccess()) {
    try {
      auto parsed = nlohmann::json::parse(defResp.body);
      if (parsed.is_object()) {
        payload = std::move(parsed);
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  if (!rule.title.empty()) {
    payload["Name"] = rule.title;
  }
  if (!rule.summary.empty()) {
    payload["Overview"] = rule.summary;
  }
  if (!rule.programEmbyId.empty()) {
    payload["ProgramId"] = rule.programEmbyId;
  }
  payload["RecordAnyChannel"] = rule.recordAnyChannel;
  if (!rule.channelEmbyId.empty()) {
    payload["ChannelId"] = rule.channelEmbyId;
  }
  payload["RecordAnyTime"] = rule.recordAnyTime;
  payload["RecordNewOnly"] = rule.recordNewOnly;
  if (rule.startTime > 0) {
    payload["StartDate"] = FormatIso8601Utc(rule.startTime);
  }
  if (rule.endTime > rule.startTime) {
    payload["EndDate"] = FormatIso8601Utc(rule.endTime);
  }
  if (rule.weekdaysMask != 0) {
    payload["Days"] = MaskToEmbyDays(rule.weekdaysMask);
  } else {
    payload["Days"] = MaskToEmbyDays(0x7Fu);
  }
  if (rule.prePaddingSec >= 0) {
    payload["PrePaddingSeconds"] = rule.prePaddingSec;
  }
  if (rule.postPaddingSec >= 0) {
    payload["PostPaddingSeconds"] = rule.postPaddingSec;
  }
  if (rule.keepUpTo > 0) {
    payload["KeepUpTo"] = rule.keepUpTo;
    payload["KeepUntil"] = "UntilSpaceNeeded";
  } else {
    payload["KeepUpTo"] = 0;
  }
  payload["Priority"] = rule.priority;

  const HttpResponse resp = SendAuthenticated("POST", "/LiveTv/SeriesTimers", payload.dump());
  if (!resp.IsSuccess()) {
    m_logger.Warning("AddSeriesTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::UpdateSeriesTimer(const EmbySeriesTimer& rule) {
  if (rule.embyId.empty()) {
    return false;
  }
  const std::string path = "/LiveTv/SeriesTimers/" + UrlEncode(rule.embyId);
  nlohmann::json payload = nlohmann::json::object();
  const HttpResponse getResp = SendAuthenticated("GET", path);
  if (getResp.IsSuccess()) {
    try {
      auto parsed = nlohmann::json::parse(getResp.body);
      if (parsed.is_object()) {
        payload = std::move(parsed);
      }
    } catch (const nlohmann::json::exception&) {
    }
  }

  payload["Id"] = rule.embyId;
  if (!rule.title.empty()) {
    payload["Name"] = rule.title;
  }
  payload["RecordAnyChannel"] = rule.recordAnyChannel;
  if (!rule.channelEmbyId.empty()) {
    payload["ChannelId"] = rule.channelEmbyId;
  }
  payload["RecordAnyTime"] = rule.recordAnyTime;
  payload["RecordNewOnly"] = rule.recordNewOnly;
  if (rule.startTime > 0) {
    payload["StartDate"] = FormatIso8601Utc(rule.startTime);
  }
  if (rule.endTime > rule.startTime) {
    payload["EndDate"] = FormatIso8601Utc(rule.endTime);
  }
  if (rule.weekdaysMask != 0) {
    payload["Days"] = MaskToEmbyDays(rule.weekdaysMask);
  }
  if (rule.prePaddingSec >= 0) {
    payload["PrePaddingSeconds"] = rule.prePaddingSec;
  }
  if (rule.postPaddingSec >= 0) {
    payload["PostPaddingSeconds"] = rule.postPaddingSec;
  }
  payload["KeepUpTo"] = std::max(0, rule.keepUpTo);
  payload["Priority"] = rule.priority;

  const HttpResponse resp = SendAuthenticated("POST", path, payload.dump());
  if (!resp.IsSuccess()) {
    m_logger.Warning("UpdateSeriesTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

bool EmbyApiClient::DeleteSeriesTimer(const std::string& embySeriesTimerId) {
  if (embySeriesTimerId.empty()) {
    return false;
  }
  const HttpResponse resp =
      SendAuthenticated("DELETE", "/LiveTv/SeriesTimers/" + UrlEncode(embySeriesTimerId));
  if (!resp.IsSuccess()) {
    m_logger.Warning("DeleteSeriesTimer failed: HTTP " + std::to_string(resp.statusCode));
    return false;
  }
  return true;
}

} // namespace emby

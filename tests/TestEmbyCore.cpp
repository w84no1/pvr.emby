#include "tests/MockHttpClient.h"
#include "tests/TestFramework.h"

#include "core/ChannelManager.h"
#include "core/DvrManager.h"
#include "core/EmbyApiClient.h"
#include "core/EmbyAuth.h"
#include "core/EmbyConfig.h"
#include "core/GenreMapper.h"
#include "core/ILogger.h"
#include "core/IdMapper.h"
#include "core/TimeUtils.h"
#include "core/TimeshiftBuffer.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <thread>

using namespace emby;
using namespace emby::testing;

namespace {

class MemoryLogger : public ILogger {
public:
  void Log(LogLevel, const std::string& message) override {
    entries.push_back(RedactSecrets(message));
  }
  std::vector<std::string> entries;
};

EmbyConfig MakeTestConfig(const std::string& url = "http://emby.local:8096") {
  EmbyConfig cfg;
  cfg.serverUrl = url;
  cfg.username = "alice";
  cfg.password = "s3cr3tPass!";
  cfg.deviceId = "dev-test-1";
  cfg.deviceName = "TestBox";
  cfg.clientVersion = "21.0.1";
  cfg.includeRadio = true;
  cfg.groupFavorites = true;
  cfg.groupTags = true;
  cfg.epgDays = 3;
  cfg.epgChunkHours = 24;
  return cfg;
}

} // namespace

TEST_CASE("EmbyConfig URL normalization, reverse proxy /emby, ResolveUrl, ExtractHost") {
  REQUIRE_EQ(NormalizeBaseUrl("  HTTPS://emby.example.com:8920/// "), "https://emby.example.com:8920");
  REQUIRE_EQ(NormalizeBaseUrl("http://192.168.1.10:8096/emby/"), "http://192.168.1.10:8096/emby");
  REQUIRE_EQ(NormalizeBaseUrl("not-a-url"), "");
  REQUIRE_EQ(NormalizeBaseUrl("http://"), "");

  REQUIRE_EQ(BuildApiUrl("http://emby.local:8096", "/LiveTv/Channels"),
             "http://emby.local:8096/emby/LiveTv/Channels");
  REQUIRE_EQ(BuildApiUrl("https://proxy.example.com/emby", "/LiveTv/Channels"),
             "https://proxy.example.com/emby/LiveTv/Channels");
  REQUIRE_EQ(BuildApiUrl("https://proxy.example.com/emby", "/emby/System/Info"),
             "https://proxy.example.com/emby/System/Info");

  REQUIRE_EQ(ResolveUrl("http://emby.local:8096", "/LiveTv/LiveStreamFiles/1/stream.ts"),
             "http://emby.local:8096/LiveTv/LiveStreamFiles/1/stream.ts");
  REQUIRE_EQ(ResolveUrl("https://proxy.example.com/emby", "/emby/Videos/1/stream.ts"),
             "https://proxy.example.com/emby/Videos/1/stream.ts");
  REQUIRE_EQ(ResolveUrl("http://emby.local:8096", "https://cdn.example.com/stream.m3u8"),
             "https://cdn.example.com/stream.m3u8");

  REQUIRE_EQ(ExtractHost("http://192.168.1.50:8096"), "192.168.1.50");
  REQUIRE_EQ(ExtractHost("https://emby.example.com/emby"), "emby.example.com");
  REQUIRE_EQ(ExtractHost("http://[::1]:8096"), "::1");
}

TEST_CASE("ILogger RedactSecrets masks tokens and passwords") {
  const std::string raw =
      "GET http://host/img?tag=1&api_key=abc123def&foo=bar "
      "X-Emby-Token: tok999\n"
      "{\"Username\":\"alice\",\"Pw\":\"hunter2\",\"AccessToken\":\"xyz789\"}";
  const std::string safe = RedactSecrets(raw);
  REQUIRE(safe.find("abc123def") == std::string::npos);
  REQUIRE(safe.find("tok999") == std::string::npos);
  REQUIRE(safe.find("hunter2") == std::string::npos);
  REQUIRE(safe.find("xyz789") == std::string::npos);
  REQUIRE(safe.find("foo=bar") != std::string::npos);
  REQUIRE(safe.find("alice") != std::string::npos);
}

TEST_CASE("TimeUtils ISO-8601 parsing, formatting, UrlEncode, Base64Encode") {
  const auto t1 = ParseIso8601Utc("2026-11-29T20:00:00.0000000Z");
  REQUIRE(t1.has_value());
  REQUIRE_EQ(FormatIso8601Utc(*t1), "2026-11-29T20:00:00Z");
  REQUIRE_EQ(FormatIsoDate(*t1), "2026-11-29");

  const auto t2 = ParseIso8601Utc("2026-11-29T22:00:00+02:00");
  REQUIRE(t2.has_value());
  REQUIRE_EQ(*t2, *t1);

  const auto t3 = ParseIso8601Utc("2026-11-29T15:00:00-05:00");
  REQUIRE(t3.has_value());
  REQUIRE_EQ(*t3, *t1);

  REQUIRE(!ParseIso8601Utc("invalid-date").has_value());
  REQUIRE(!ParseIso8601Utc("2026-13-01T00:00:00Z").has_value());

  REQUIRE_EQ(UrlEncode("News & Sports/HD"), "News%20%26%20Sports%2FHD");
  REQUIRE_EQ(Base64Encode("{\"a\":1}"), "eyJhIjoxfQ==");
}

TEST_CASE("IdMapper deterministic UIDs and ATSC channel number parsing") {
  const uint32_t h1 = HashToUid("c00d80373b65f30397402455fed9d0f3");
  const uint32_t h2 = HashToUid("c00d80373b65f30397402455fed9d0f3");
  REQUIRE(h1 != 0u);
  REQUIRE(h1 <= 0x7FFFFFFFu);
  REQUIRE_EQ(h1, h2);

  for (int i = 1; i <= 50; ++i) {
    const uint32_t h = HashToUid("ch-" + std::to_string(i));
    REQUIRE(h > 0u);
    REQUIRE(h <= 0x7FFFFFFFu);
  }

  IdMapper mapper;
  const uint32_t uidA = mapper.GetOrCreateChannelUid("chan-a");
  const uint32_t uidB = mapper.GetOrCreateChannelUid("chan-b");
  REQUIRE(uidA != 0u);
  REQUIRE(uidB != 0u);
  REQUIRE(uidA != uidB);
  REQUIRE_EQ(mapper.GetOrCreateChannelUid("chan-a"), uidA);
  REQUIRE_EQ(*mapper.FindEmbyChannelId(uidA), "chan-a");

  auto p1 = ParseChannelNumber("5");
  REQUIRE_EQ(p1.major, 5u);
  REQUIRE_EQ(p1.minor, 0u);

  auto p2 = ParseChannelNumber("7.1");
  REQUIRE_EQ(p2.major, 7u);
  REQUIRE_EQ(p2.minor, 1u);

  auto p3 = ParseChannelNumber(" 12-3 ");
  REQUIRE_EQ(p3.major, 12u);
  REQUIRE_EQ(p3.minor, 3u);

  auto p4 = ParseChannelNumber("HD");
  REQUIRE_EQ(p4.major, 0u);
  REQUIRE_EQ(p4.minor, 0u);
}

TEST_CASE("GenreMapper maps Emby flags and strings to DVB-EIT constants") {
  auto gSports = MapEmbyGenres({"Talk"}, false, false, true, false);
  REQUIRE_EQ(gSports.genreType, kGenreSports);

  auto gNews = MapEmbyGenres({}, false, true, false, false);
  REQUIRE_EQ(gNews.genreType, kGenreNewsCurrentAffairs);

  auto gMovie = MapEmbyGenres({"Action", "Thriller"}, false, false, false, false);
  REQUIRE_EQ(gMovie.genreType, kGenreMovieDrama);

  auto gFallback = MapEmbyGenres({"CustomGenre", "Local"}, false, false, false, false);
  REQUIRE_EQ(gFallback.genreType, kGenreUseString);
  REQUIRE_EQ(gFallback.genreDescription, "CustomGenre, Local");
}

TEST_CASE("EmbyAuth authenticates and handles invalid credentials & 401 retry") {
  MockHttpClient http;
  MemoryLogger log;
  const EmbyConfig cfg = MakeTestConfig();
  EmbyAuth auth(cfg, http, log);

  // 1. Invalid credentials
  http.EnqueueResponse(HttpResponse{401, "", "Unauthorized"});
  std::string err;
  REQUIRE_EQ(auth.Authenticate(&err), AuthResult::InvalidCredentials);
  REQUIRE(!auth.GetSession().has_value());

  // 2. Valid auth
  http.EnqueueResponse(HttpResponse{
      200,
      R"({"AccessToken":"tok-1","ServerId":"srv-1","User":{"Id":"usr-1","Name":"alice"}})",
      ""});
  REQUIRE_EQ(auth.Authenticate(&err), AuthResult::Ok);
  REQUIRE(auth.GetSession().has_value());
  REQUIRE_EQ(auth.GetSession()->accessToken, "tok-1");
  REQUIRE_EQ(auth.GetSession()->userId, "usr-1");

  const auto reqs = http.RecordedRequests();
  REQUIRE_EQ(reqs.size(), 2u);
  REQUIRE_EQ(reqs[1].method, "POST");
  REQUIRE_EQ(reqs[1].url, "http://emby.local:8096/emby/Users/AuthenticateByName");
  REQUIRE(reqs[1].headers.at("X-Emby-Authorization").find("Kodi PVR Emby") != std::string::npos);

  // 3. Auto re-auth on 401 during API call
  http.ClearRecorded();
  EmbyApiClient api(cfg, auth, http, log);
  http.EnqueueResponse(HttpResponse{401, "", "Expired token"});
  http.EnqueueResponse(HttpResponse{
      200,
      R"({"AccessToken":"tok-2","ServerId":"srv-1","User":{"Id":"usr-1","Name":"alice"}})",
      ""});
  http.EnqueueResponse(HttpResponse{
      200, R"({"ServerName":"My Emby","Version":"4.8.10.0","Id":"srv-1"})", ""});

  const auto srv = api.GetServerInfo();
  REQUIRE(srv.has_value());
  REQUIRE_EQ(srv->serverName, "My Emby");
  REQUIRE_EQ(srv->version, "4.8.10.0");
  REQUIRE_EQ(auth.GetSession()->accessToken, "tok-2");
}

TEST_CASE("ChannelManager fetches paginated channels and builds Favorites + Tag groups") {
  MockHttpClient http;
  MemoryLogger log;
  const EmbyConfig cfg = MakeTestConfig();
  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);

  http.SetDefaultHandler([](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-ch","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.url.find("/LiveTv/Channels") != std::string::npos) {
      REQUIRE(req.url.find("Fields=Tags,TagItems,ChannelInfo") != std::string::npos ||
              req.url.find("Fields=Tags%2CTagItems%2CChannelInfo") != std::string::npos);
      return HttpResponse{200, R"({
        "TotalRecordCount": 3,
        "Items": [
          {
            "Id": "ch-2",
            "Name": "ESPN HD",
            "ChannelNumber": "205",
            "ChannelType": "TV",
            "Tags": ["Sports", "HD"],
            "TagItems": [{"Name": "DIRECTV: Sports", "Id": 11817740}, {"Name": "HD", "Id": 100}],
            "ImageTags": {"Primary": "img2"},
            "UserData": {"IsFavorite": true}
          },
          {
            "Id": "ch-1",
            "Name": "WABC DT1",
            "ChannelNumber": "7.1",
            "ChannelType": "TV",
            "TagItems": [{"Name": "US Local", "Id": 11817750}, {"Name": "HD", "Id": 100}],
            "PrimaryImageTag": "img1",
            "UserData": {"IsFavorite": false}
          },
          {
            "Id": "ch-3",
            "Name": "Jazz FM",
            "ChannelNumber": "101",
            "ChannelType": "Radio",
            "Tags": ["Music"],
            "UserData": {"IsFavorite": true}
          }
        ]
      })",
                          ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  ChannelManager mgr;
  REQUIRE(mgr.Refresh(api, cfg));
  REQUIRE_EQ(mgr.GetChannelCount(), 3);

  const auto tv = mgr.GetChannels(false);
  REQUIRE_EQ(tv.size(), 2u);
  REQUIRE_EQ(tv[0].name, "WABC DT1");
  REQUIRE_EQ(tv[0].channelNumber, 7u);
  REQUIRE_EQ(tv[0].subChannelNumber, 1u);
  REQUIRE_EQ(tv[0].iconUrl,
             "http://emby.local:8096/emby/Items/ch-1/Images/Primary?tag=img1&maxHeight=240&quality=80&api_key=tok-ch");
  REQUIRE_EQ(tv[1].name, "ESPN HD");
  REQUIRE_EQ(tv[1].channelNumber, 205u);

  const auto radio = mgr.GetChannels(true);
  REQUIRE_EQ(radio.size(), 1u);
  REQUIRE_EQ(radio[0].name, "Jazz FM");

  const auto tvGroups = mgr.GetChannelGroups(false);
  REQUIRE_EQ(tvGroups.size(), 5u); // Favorites, DIRECTV: Sports, HD, Sports, US Local
  REQUIRE_EQ(tvGroups[0].name, "Favorites");
  REQUIRE_EQ(tvGroups[1].name, "DIRECTV: Sports");
  REQUIRE_EQ(tvGroups[2].name, "HD");
  REQUIRE_EQ(tvGroups[3].name, "Sports");
  REQUIRE_EQ(tvGroups[4].name, "US Local");

  const auto hdMembers = mgr.GetChannelGroupMembers("HD", false);
  REQUIRE_EQ(hdMembers.size(), 2u);
  const auto usLocalMembers = mgr.GetChannelGroupMembers("US Local", false);
  REQUIRE_EQ(usLocalMembers.size(), 1u);
  REQUIRE_EQ(usLocalMembers[0].embyId, "ch-1");
}

TEST_CASE("EmbyApiClient GetPrograms chunks requests and parses EPG metadata") {
  MockHttpClient http;
  MemoryLogger log;
  EmbyConfig cfg = MakeTestConfig();
  cfg.epgChunkHours = 24;
  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);

  IdMapper mapper;
  const uint32_t uid = mapper.GetOrCreateChannelUid("ch-1");

  int programGetCount = 0;
  http.SetDefaultHandler([&programGetCount](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-epg","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.url.find("/LiveTv/Programs") != std::string::npos) {
      ++programGetCount;
      REQUIRE_EQ(req.method, "GET");
      REQUIRE(req.url.find("ChannelIds=ch-1") != std::string::npos);
      REQUIRE(req.url.find("MinEndDate=") != std::string::npos);
      REQUIRE(req.url.find("MaxStartDate=") != std::string::npos);
      REQUIRE(req.url.find("Fields=Overview%2CGenres") != std::string::npos ||
              req.url.find("Fields=Overview,Genres") != std::string::npos);
      return HttpResponse{200, R"({
        "Items": [
          {
            "Id": "prog-100",
            "ChannelId": "ch-1",
            "Name": "Evening News",
            "EpisodeTitle": "Special Report",
            "Overview": "Top stories.",
            "StartDate": "2026-11-29T20:00:00.0000000Z",
            "EndDate": "2026-11-29T21:00:00.0000000Z",
            "ParentIndexNumber": 4,
            "IndexNumber": 12,
            "ProductionYear": 2026,
            "PremiereDate": "2026-11-29T00:00:00Z",
            "IsSeries": true,
            "IsNews": true,
            "IsLive": true,
            "Genres": ["News"],
            "ImageTags": {"Primary": "pimg1"}
          }
        ]
      })",
                          ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  const std::time_t start = *ParseIso8601Utc("2026-11-29T00:00:00Z");
  const std::time_t end = start + 48 * 3600; // 2 chunks of 24h
  std::vector<EmbyProgram> programs;
  REQUIRE(api.GetPrograms({"ch-1"}, start, end, mapper, programs));
  REQUIRE_EQ(programGetCount, 2);
  REQUIRE_EQ(programs.size(), 1u); // deduplicated across chunks
  REQUIRE_EQ(programs[0].channelUniqueId, uid);
  REQUIRE_EQ(programs[0].title, "Evening News");
  REQUIRE_EQ(programs[0].episodeTitle, "Special Report");
  REQUIRE_EQ(programs[0].seasonNumber, 4);
  REQUIRE_EQ(programs[0].episodeNumber, 12);
  REQUIRE_EQ(programs[0].firstAired, "2026-11-29");
  REQUIRE_EQ(programs[0].genreType, kGenreNewsCurrentAffairs);
  REQUIRE(programs[0].isLive);
  REQUIRE(programs[0].iconUrl.find("/Items/prog-100/Images/Primary?tag=pimg1") != std::string::npos);
  REQUIRE_EQ(mapper.FindEmbyProgramId(programs[0].uniqueBroadcastId).value_or(""), "prog-100");
}

TEST_CASE("EmbyApiClient OpenLiveStream, session reporting, and CloseLiveStream") {
  MockHttpClient http;
  MemoryLogger log;
  const EmbyConfig cfg = MakeTestConfig();
  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);

  http.SetDefaultHandler([](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-play","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.url.find("/PlaybackInfo") != std::string::npos) {
      return HttpResponse{200, R"({
        "PlaySessionId": "ps-1",
        "MediaSources": [{
          "Id": "ms-1",
          "LiveStreamId": "ls-99",
          "Container": "ts",
          "DirectStreamUrl": "/LiveTv/LiveStreamFiles/ls-99/stream.ts"
        }]
      })",
                          ""};
    }
    if (req.url.find("/Sessions/Playing") != std::string::npos ||
        req.url.find("/LiveStreams/Close") != std::string::npos) {
      return HttpResponse{204, "", ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  const auto info = api.OpenLiveStream("ch-1", StreamMode::DirectManaged);
  REQUIRE(info.has_value());
  REQUIRE_EQ(info->liveStreamId, "ls-99");
  REQUIRE_EQ(info->playSessionId, "ps-1");
  REQUIRE_EQ(info->mediaSourceId, "ms-1");
  REQUIRE(!info->isHls);
  REQUIRE_EQ(info->streamUrl,
             "http://emby.local:8096/LiveTv/LiveStreamFiles/ls-99/stream.ts?api_key=tok-play");

  api.ReportPlaybackStart(*info);
  api.ReportPlaybackProgress(*info);
  api.ReportPlaybackStopped(*info);
  api.CloseLiveStream(info->liveStreamId);

  const auto reqs = http.RecordedRequests();
  bool sawStart = false, sawProg = false, sawStop = false, sawClose = false;
  for (const auto& r : reqs) {
    if (r.url.find("/Sessions/Playing/Progress") != std::string::npos) {
      sawProg = true;
    } else if (r.url.find("/Sessions/Playing/Stopped") != std::string::npos) {
      sawStop = true;
    } else if (r.url.find("/Sessions/Playing") != std::string::npos) {
      sawStart = true;
    } else if (r.url.find("/LiveStreams/Close?LiveStreamId=ls-99") != std::string::npos) {
      sawClose = true;
      REQUIRE_EQ(r.method, "POST");
    }
  }
  REQUIRE(sawStart);
  REQUIRE(sawProg);
  REQUIRE(sawStop);
  REQUIRE(sawClose);
}

TEST_CASE("TimeshiftBuffer multi-segment write, seek, ring eviction, and cleanup") {
  const auto testDir =
      std::filesystem::temp_directory_path() / "pvr_emby_ts_test_basic";
  std::error_code ec;
  std::filesystem::remove_all(testDir, ec);

  {
    // 512-byte segments, 1280-byte max buffer, 384-byte RAM tail => tests both cold disk fallback and RAM hot-tail
    TimeshiftBuffer buf(testDir, 1280, 512, 384);
    REQUIRE(buf.Open());

    std::vector<unsigned char> payload(2200);
    for (std::size_t i = 0; i < payload.size(); ++i) {
      payload[i] = static_cast<unsigned char>((i * 13 + 7) & 0xFF);
    }

    // Write in 300-byte chunks across multiple segments
    for (std::size_t pos = 0; pos < payload.size(); pos += 300) {
      const std::size_t n = std::min<std::size_t>(300, payload.size() - pos);
      REQUIRE(buf.Write(payload.data() + pos, n));
    }

    REQUIRE_EQ(buf.Length(), static_cast<int64_t>(payload.size()));
    REQUIRE(buf.EarliestOffset() > 0); // oldest segment(s) evicted

    // Verify invalid whence and negative target
    REQUIRE_EQ(buf.Seek(0, 99), -1);
    REQUIRE_EQ(buf.Seek(-10, SEEK_SET), -1);

    // Seek to earliest available and read sequentially to end
    const int64_t earliest = buf.EarliestOffset();
    REQUIRE_EQ(buf.Seek(0, SEEK_SET), earliest);
    std::vector<unsigned char> out;
    unsigned char tmp[256];
    while (buf.ReadOffset() < buf.Length()) {
      const int got = buf.Read(tmp, sizeof(tmp));
      REQUIRE(got > 0);
      out.insert(out.end(), tmp, tmp + got);
    }
    REQUIRE_EQ(out.size(), payload.size() - static_cast<std::size_t>(earliest));
    for (std::size_t i = 0; i < out.size(); ++i) {
      REQUIRE_EQ(out[i], payload[static_cast<std::size_t>(earliest) + i]);
    }

    // Rewind 128 bytes via SEEK_CUR and fast-forward via SEEK_END
    const int64_t backPos = buf.Seek(-128, SEEK_CUR);
    REQUIRE_EQ(backPos, buf.Length() - 128);
    REQUIRE(buf.IsNearLiveEdge(256));
    REQUIRE_EQ(buf.Seek(0, SEEK_END), buf.Length());

    const auto st = buf.GetStreamTimes();
    REQUIRE(st.startTime > 0);
    REQUIRE_EQ(st.ptsStart, 0);
    REQUIRE(st.ptsEnd >= st.ptsBegin);

    buf.Close();
  }

  // All segment files deleted on Close()
  std::size_t remainingFiles = 0;
  for (const auto& e : std::filesystem::directory_iterator(testDir, ec)) {
    if (e.is_regular_file(ec)) {
      ++remainingFiles;
    }
  }
  REQUIRE_EQ(remainingFiles, 0u);
  std::filesystem::remove_all(testDir, ec);
}

TEST_CASE("TimeshiftBuffer concurrent reader blocks until Write or Close and CleanupStaleFiles") {
  const auto testDir =
      std::filesystem::temp_directory_path() / "pvr_emby_ts_test_async";
  std::error_code ec;
  std::filesystem::remove_all(testDir, ec);
  std::filesystem::create_directories(testDir, ec);

  // Drop a stale file and verify CleanupStaleFiles removes it
  {
    std::ofstream stale(testDir / "ts_stale_0.ts", std::ios::binary);
    stale << "stale";
  }
  TimeshiftBuffer::CleanupStaleFiles(testDir);
  REQUIRE(!std::filesystem::exists(testDir / "ts_stale_0.ts", ec));

  TimeshiftBuffer buf(testDir, 4096, 1024);
  REQUIRE(buf.Open());

  std::vector<unsigned char> received;
  int finalRead = 999;
  std::thread reader([&]() {
    unsigned char chunk[64];
    while (true) {
      const int n = buf.Read(chunk, sizeof(chunk));
      if (n <= 0) {
        finalRead = n;
        break;
      }
      received.insert(received.end(), chunk, chunk + n);
    }
  });

  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  const unsigned char msg[] = {'E', 'M', 'B', 'Y', '-', 'T', 'S'};
  REQUIRE(buf.Write(msg, sizeof(msg)));
  std::this_thread::sleep_for(std::chrono::milliseconds(30));
  buf.Close();
  reader.join();

  REQUIRE_EQ(received.size(), sizeof(msg));
  for (std::size_t i = 0; i < sizeof(msg); ++i) {
    REQUIRE_EQ(received[i], msg[i]);
  }
  REQUIRE_EQ(finalRead, -1); // Close() unblocks blocked reader with -1

  std::filesystem::remove_all(testDir, ec);
}

TEST_CASE("EmbyApiClient transcoding and server-buffer profiles + StopActiveEncoding") {
  MockHttpClient http;
  MemoryLogger log;
  EmbyConfig cfg = MakeTestConfig();
  cfg.deviceId = "dev-win-1";
  cfg.timeshiftMode = TimeshiftMode::ServerBuffer;
  cfg.transcodingEnabled = true;
  cfg.transcodeVideoCodec = "hevc";
  cfg.transcodeAudioCodec = "ac3";
  cfg.transcodeMaxBitrateMbps = 6;
  cfg.transcodeMaxHeight = 720;

  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);

  std::string capturedUrl;
  std::string capturedBody;
  bool deletedEncoding = false;
  http.SetDefaultHandler([&](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-tc","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.url.find("/Items/ch-9/PlaybackInfo") != std::string::npos) {
      capturedUrl = req.url;
      capturedBody = req.body;
      return HttpResponse{200, R"({
        "PlaySessionId": "ps-tc-1",
        "MediaSources": [{
          "Id": "ms-9",
          "LiveStreamId": "ls-9",
          "Container": "ts",
          "TranscodingUrl": "/Videos/ch-9/master.m3u8?PlaySessionId=ps-tc-1&maxwidth=1280"
        }]
      })",
                          ""};
    }
    if (req.method == "DELETE" && req.url.find("/Videos/ActiveEncodings") != std::string::npos) {
      REQUIRE(req.url.find("DeviceId=dev-win-1") != std::string::npos);
      REQUIRE(req.url.find("PlaySessionId=ps-tc-1") != std::string::npos);
      deletedEncoding = true;
      return HttpResponse{204, "", ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  const auto info = api.OpenLiveStream("ch-9", StreamMode::DirectUrlOrHls);
  REQUIRE(info.has_value());
  REQUIRE(info->isTranscoding);
  REQUIRE(info->isHls);
  REQUIRE_EQ(info->container, "hls");
  REQUIRE(capturedUrl.find("MaxStreamingBitrate=6000000") != std::string::npos);
  REQUIRE(info->streamUrl.find("MaxWidth=") == std::string::npos); // already present case-insensitively
  REQUIRE(info->streamUrl.find("maxwidth=1280") != std::string::npos);
  REQUIRE(info->streamUrl.find("MaxHeight=720") != std::string::npos);
  REQUIRE(info->streamUrl.find("VideoBitrate=6000000") != std::string::npos);

  const auto reqJson = nlohmann::json::parse(capturedBody);
  REQUIRE_EQ(reqJson["EnableDirectPlay"].get<bool>(), false);
  REQUIRE_EQ(reqJson["EnableDirectStream"].get<bool>(), false);
  REQUIRE_EQ(reqJson["AllowVideoStreamCopy"].get<bool>(), false);
  REQUIRE_EQ(reqJson["MaxStreamingBitrate"].get<int64_t>(), 6000000LL);
  REQUIRE(reqJson["DeviceProfile"]["DirectPlayProfiles"].empty());
  REQUIRE_EQ(reqJson["DeviceProfile"]["TranscodingProfiles"][0]["Protocol"].get<std::string>(), "hls");
  REQUIRE_EQ(reqJson["DeviceProfile"]["TranscodingProfiles"][0]["VideoCodec"].get<std::string>(), "hevc");
  REQUIRE_EQ(reqJson["DeviceProfile"]["TranscodingProfiles"][0]["AudioCodec"].get<std::string>(), "ac3");
  const auto& conds = reqJson["DeviceProfile"]["CodecProfiles"][0]["Conditions"];
  REQUIRE_EQ(conds.size(), 2u);
  REQUIRE_EQ(conds[0]["Property"].get<std::string>(), "Height");
  REQUIRE_EQ(conds[0]["Value"].get<std::string>(), "720");
  REQUIRE_EQ(conds[1]["Property"].get<std::string>(), "Width");
  REQUIRE_EQ(conds[1]["Value"].get<std::string>(), "1280");

  api.StopActiveEncoding(info->playSessionId);
  REQUIRE(deletedEncoding);

  // Also verify 480p derives MaxWidth=854 and ServerBuffer remux (transcodingEnabled=false) leaves isTranscoding=false
  EmbyConfig cfg480 = MakeTestConfig();
  cfg480.transcodingEnabled = true;
  cfg480.transcodeMaxHeight = 480;
  cfg480.transcodeMaxBitrateMbps = 4;
  EmbyAuth auth480(cfg480, http, log);
  EmbyApiClient api480(cfg480, auth480, http, log);
  const auto info480 = api480.OpenLiveStream("ch-9", StreamMode::DirectManaged);
  REQUIRE(info480.has_value());
  const auto j480 = nlohmann::json::parse(capturedBody);
  REQUIRE_EQ(j480["DeviceProfile"]["CodecProfiles"][0]["Conditions"][1]["Value"].get<std::string>(),
             "854");

  EmbyConfig cfgRemux = MakeTestConfig();
  cfgRemux.timeshiftMode = TimeshiftMode::ServerBuffer;
  cfgRemux.transcodingEnabled = false;
  EmbyAuth authRemux(cfgRemux, http, log);
  EmbyApiClient apiRemux(cfgRemux, authRemux, http, log);
  const auto infoRemux = apiRemux.OpenLiveStream("ch-9", StreamMode::DirectUrlOrHls);
  REQUIRE(infoRemux.has_value());
  REQUIRE(infoRemux->isHls);
  REQUIRE(!infoRemux->isTranscoding);
  REQUIRE_EQ(infoRemux->container, "hls");
  const auto jRemux = nlohmann::json::parse(capturedBody);
  REQUIRE_EQ(jRemux["DeviceProfile"]["TranscodingProfiles"][0]["VideoCodec"].get<std::string>(),
             "h264,hevc");
}

TEST_CASE("EmbyApiClient recordings, in-progress StartTimeTicks=0, and DvrManager timers") {
  MockHttpClient http;
  MemoryLogger log;
  EmbyConfig cfg = MakeTestConfig();
  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);

  IdMapper mapper;
  const uint32_t chUid = mapper.GetOrCreateChannelUid("ch-7");

  bool postedOneShot = false;
  bool postedSeries = false;
  bool deletedTimer = false;
  bool deletedRec = false;
  std::string recPlaybackBody;

  http.SetDefaultHandler([&](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-dvr","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/Recordings?") != std::string::npos) {
      return HttpResponse{200, R"({
        "TotalRecordCount": 2,
        "Items": [
          {
            "Id": "rec-1",
            "Name": "Pilot",
            "SeriesName": "Alpha Show",
            "Overview": "In progress test.",
            "ChannelId": "ch-7",
            "ChannelName": "CBS",
            "ChannelType": "TV",
            "Status": "InProgress",
            "StartDate": "2026-12-08T18:00:00Z",
            "EndDate": "2026-12-08T19:00:00Z",
            "ParentIndexNumber": 1,
            "IndexNumber": 1,
            "IsSeries": true,
            "MediaSources": [{"Id": "rec-1", "Size": 104857600}],
            "UserData": {"PlayCount": 0, "PlaybackPositionTicks": 0}
          },
          {
            "Id": "rec-2",
            "Name": "Evening Movie",
            "ChannelId": "ch-7",
            "ChannelName": "CBS",
            "Status": "Completed",
            "StartDate": "2026-12-07T20:00:00Z",
            "RunTimeTicks": 36000000000,
            "IsMovie": true,
            "UserData": {"PlayCount": 1, "Played": true, "PlaybackPositionTicks": 1200000000}
          }
        ]
      })",
                          ""};
    }
    if (req.method == "POST" && req.url.find("/Items/rec-1/PlaybackInfo") != std::string::npos) {
      recPlaybackBody = req.body;
      REQUIRE(req.url.find("StartTimeTicks=0") != std::string::npos);
      REQUIRE(req.url.find("AutoOpenLiveStream=true") == std::string::npos);
      return HttpResponse{200, R"({
        "PlaySessionId": "ps-rec-1",
        "MediaSources": [{
          "Id": "rec-1",
          "Size": 209715200,
          "RunTimeTicks": 36000000000,
          "Container": "ts",
          "DirectStreamUrl": "/Videos/rec-1/stream.ts?Static=true&MediaSourceId=rec-1"
        }]
      })",
                          ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/Timers/Defaults") != std::string::npos) {
      return HttpResponse{200, R"({"PrePaddingSeconds": 60, "PostPaddingSeconds": 120})", ""};
    }
    if (req.method == "POST" && req.url.find("/LiveTv/Timers") != std::string::npos) {
      const auto j = nlohmann::json::parse(req.body);
      REQUIRE_EQ(j["ChannelId"].get<std::string>(), "ch-7");
      REQUIRE_EQ(j["ProgramId"].get<std::string>(), "prog-55");
      REQUIRE_EQ(j["PrePaddingSeconds"].get<int>(), 180);
      postedOneShot = true;
      return HttpResponse{204, "", ""};
    }
    if (req.method == "POST" && req.url.find("/LiveTv/SeriesTimers") != std::string::npos) {
      const auto j = nlohmann::json::parse(req.body);
      REQUIRE_EQ(j["Name"].get<std::string>(), "Nightly Show");
      REQUIRE_EQ(j["RecordNewOnly"].get<bool>(), true);
      REQUIRE_EQ(j["KeepUpTo"].get<int>(), 5);
      REQUIRE_EQ(j["Days"].size(), 2u);
      REQUIRE_EQ(j["Days"][0].get<std::string>(), "Monday");
      REQUIRE_EQ(j["Days"][1].get<std::string>(), "Friday");
      postedSeries = true;
      return HttpResponse{204, "", ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/Timers") != std::string::npos) {
      return HttpResponse{200, R"({
        "Items": [{
          "Id": "tm-1",
          "SeriesTimerId": "st-1",
          "ChannelId": "ch-7",
          "ProgramId": "prog-55",
          "Name": "Pilot",
          "StartDate": "2026-12-08T18:00:00Z",
          "EndDate": "2026-12-08T19:00:00Z",
          "Status": "InProgress",
          "PrePaddingSeconds": 180,
          "PostPaddingSeconds": 300
        }]
      })",
                          ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/SeriesTimers") != std::string::npos) {
      return HttpResponse{200, R"({
        "Items": [{
          "Id": "st-1",
          "ChannelId": "ch-7",
          "Name": "Nightly Show",
          "RecordAnyChannel": false,
          "RecordAnyTime": true,
          "RecordNewOnly": true,
          "Days": ["Monday", "Wednesday"],
          "KeepUpTo": 5,
          "PrePaddingSeconds": 120,
          "PostPaddingSeconds": 180
        }]
      })",
                          ""};
    }
    if (req.method == "DELETE" && req.url.find("/LiveTv/Timers/tm-1") != std::string::npos) {
      deletedTimer = true;
      return HttpResponse{204, "", ""};
    }
    if (req.method == "DELETE" && req.url.find("/LiveTv/Recordings/rec-2") != std::string::npos) {
      deletedRec = true;
      return HttpResponse{204, "", ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  DvrManager dvr;
  dvr.RefreshAll(api, mapper);
  REQUIRE_EQ(dvr.GetRecordingCount(), 2);
  REQUIRE_EQ(dvr.GetTotalTimerCount(), 2);

  const auto recs = dvr.GetRecordings();
  REQUIRE_EQ(recs[0].embyId, "rec-1");
  REQUIRE_EQ(recs[0].seriesName, "Alpha Show");
  REQUIRE(recs[0].isInProgress);
  REQUIRE_EQ(recs[0].channelUniqueId, static_cast<int>(chUid));
  REQUIRE_EQ(recs[0].sizeInBytes, 104857600LL);
  REQUIRE_EQ(recs[1].lastPlayedPositionSec, 120);
  REQUIRE_EQ(recs[1].playCount, 1);

  const auto pb = api.OpenRecordingPlayback("rec-1", true, false);
  REQUIRE(pb.has_value());
  REQUIRE(pb->isInProgressRecording);
  REQUIRE_EQ(pb->fileSizeBytes, 209715200LL);
  REQUIRE_EQ(pb->durationSec, 3600);
  REQUIRE(!recPlaybackBody.empty());
  const auto pbReqJson = nlohmann::json::parse(recPlaybackBody);
  REQUIRE_EQ(pbReqJson["StartTimeTicks"].get<int64_t>(), 0LL);
  REQUIRE_EQ(pbReqJson["AutoOpenLiveStream"].get<bool>(), false);

  EmbyTimer oneShot;
  oneShot.channelEmbyId = "ch-7";
  oneShot.programEmbyId = "prog-55";
  oneShot.title = "Pilot";
  oneShot.startTime = *ParseIso8601Utc("2026-12-08T18:00:00Z");
  oneShot.endTime = *ParseIso8601Utc("2026-12-08T19:00:00Z");
  oneShot.prePaddingSec = 180;
  REQUIRE(api.AddOneShotTimer(oneShot));
  REQUIRE(postedOneShot);

  EmbySeriesTimer rule;
  rule.title = "Nightly Show";
  rule.channelEmbyId = "ch-7";
  rule.recordNewOnly = true;
  rule.keepUpTo = 5;
  rule.weekdaysMask = (1u << 0) | (1u << 4); // Monday, Friday
  REQUIRE(api.AddSeriesTimer(rule));
  REQUIRE(postedSeries);

  const auto fetchedTimers = dvr.GetTimers();
  REQUIRE_EQ(fetchedTimers.size(), 1u);
  REQUIRE_EQ(fetchedTimers[0].parentClientIndex, SeriesTimerUidFromEmbyId("st-1"));
  REQUIRE(fetchedTimers[0].status == EmbyTimerStatus::InProgress);

  const auto fetchedSeries = dvr.GetSeriesTimers();
  REQUIRE_EQ(fetchedSeries.size(), 1u);
  REQUIRE_EQ(fetchedSeries[0].weekdaysMask, (1u << 0) | (1u << 2));

  REQUIRE(api.DeleteOneShotTimer("tm-1"));
  REQUIRE(deletedTimer);
  REQUIRE(api.DeleteRecording("rec-2"));
  REQUIRE(deletedRec);
}

TEST_CASE("EmbyApiClient discovers Recordings library folder on Emby 4.10 fallback") {
  MockHttpClient http;
  MemoryLogger log;
  EmbyConfig cfg = MakeTestConfig();
  EmbyAuth auth(cfg, http, log);
  EmbyApiClient api(cfg, auth, http, log);
  IdMapper mapper;

  bool deletedViaItems = false;
  http.SetDefaultHandler([&](const HttpRequest& req) -> HttpResponse {
    if (req.url.find("/Users/AuthenticateByName") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"AccessToken":"tok-410","ServerId":"srv-1","User":{"Id":"u1","Name":"alice"}})",
          ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/Recordings?") != std::string::npos) {
      return HttpResponse{200, R"({"TotalRecordCount":0,"Items":[]})", ""};
    }
    if (req.method == "GET" && req.url.find("/LiveTv/Recordings/Folders") != std::string::npos) {
      return HttpResponse{200, R"({"TotalRecordCount":0,"Items":[]})", ""};
    }
    if (req.method == "GET" && req.url.find("/Library/VirtualFolders") != std::string::npos) {
      return HttpResponse{
          200,
          R"([{"Name":"Movies","ItemId":"9","Locations":["/video/movies"]},{"Name":"Recordings","ItemId":"6358467","Locations":["/config/data/livetv/recordings"]}])",
          ""};
    }
    if (req.method == "GET" && req.url.find("/Users/u1/Views") != std::string::npos) {
      return HttpResponse{
          200,
          R"({"Items":[{"Id":"6358467","Name":"Recordings","Type":"CollectionFolder"}]})",
          ""};
    }
    if (req.method == "GET" &&
        req.url.find("/Users/u1/Items?ParentId=6358467") != std::string::npos) {
      return HttpResponse{200, R"({
        "TotalRecordCount": 1,
        "Items": [{
          "Id": "10036889",
          "Name": "Holiday Special",
          "Type": "Movie",
          "MediaType": "Video",
          "DateCreated": "2024-12-25T03:15:30Z",
          "RunTimeTicks": 80996472220,
          "MediaSources": [{"Id": "10036889", "Size": 4601413632}]
        }]
      })",
                          ""};
    }
    if (req.method == "GET" && req.url.find("/Users/u1/Items/10036889") != std::string::npos) {
      return HttpResponse{200, R"({
        "Id": "10036889",
        "Name": "Holiday Special",
        "MediaSources": [{"Id": "10036889", "Size": 4601413632}]
      })",
                          ""};
    }
    if (req.method == "DELETE" && req.url.find("/LiveTv/Recordings/10036889") != std::string::npos) {
      return HttpResponse{404, "", "Not Found"};
    }
    if (req.method == "DELETE" && req.url.find("/Items/10036889") != std::string::npos) {
      deletedViaItems = true;
      return HttpResponse{204, "", ""};
    }
    return HttpResponse{404, "", "Not Found"};
  });

  std::vector<EmbyRecording> recs;
  REQUIRE(api.GetRecordings(mapper, recs));
  REQUIRE_EQ(recs.size(), 1u);
  REQUIRE_EQ(recs[0].embyId, "10036889");
  REQUIRE_EQ(recs[0].title, "Holiday Special");
  REQUIRE_EQ(recs[0].sizeInBytes, 4601413632LL);
  REQUIRE_EQ(recs[0].durationSec, 8099);

  const auto single = api.GetRecording("10036889", mapper);
  REQUIRE(single.has_value());
  REQUIRE_EQ(single->sizeInBytes, 4601413632LL);

  REQUIRE(api.DeleteRecording("10036889"));
  REQUIRE(deletedViaItems);
}

int main() {
  return ::testfw::RunAllTests();
}

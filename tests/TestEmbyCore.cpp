#include "tests/MockHttpClient.h"
#include "tests/TestFramework.h"

#include "core/ChannelManager.h"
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
      return HttpResponse{200, R"({
        "TotalRecordCount": 3,
        "Items": [
          {
            "Id": "ch-2",
            "Name": "ESPN HD",
            "ChannelNumber": "205",
            "ChannelType": "TV",
            "Tags": ["Sports", "HD"],
            "ImageTags": {"Primary": "img2"},
            "UserData": {"IsFavorite": true}
          },
          {
            "Id": "ch-1",
            "Name": "WABC DT1",
            "ChannelNumber": "7.1",
            "ChannelType": "TV",
            "Tags": ["News", "HD"],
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
  REQUIRE_EQ(tvGroups.size(), 4u); // Favorites, HD, News, Sports
  REQUIRE_EQ(tvGroups[0].name, "Favorites");
  REQUIRE_EQ(tvGroups[1].name, "HD");
  REQUIRE_EQ(tvGroups[2].name, "News");
  REQUIRE_EQ(tvGroups[3].name, "Sports");

  const auto hdMembers = mgr.GetChannelGroupMembers("HD", false);
  REQUIRE_EQ(hdMembers.size(), 2u);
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

int main() {
  return ::testfw::RunAllTests();
}

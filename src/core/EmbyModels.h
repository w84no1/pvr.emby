#pragma once

#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

namespace emby {

struct EmbyAuthSession {
  std::string accessToken;
  std::string userId;
  std::string serverId;
  std::string userName;
};

struct EmbyServerInfo {
  std::string serverName;
  std::string version;
  std::string id;
};

struct EmbyLiveTvInfo {
  bool isEnabled = false;
  std::vector<std::string> enabledUsers;
};

struct EmbyChannel {
  std::string embyId;
  uint32_t uniqueId = 0;
  std::string name;
  unsigned int channelNumber = 0;
  unsigned int subChannelNumber = 0;
  bool isRadio = false;
  bool isFavorite = false;
  std::string iconUrl;
  std::vector<std::string> tags;
};

struct EmbyChannelGroup {
  std::string name;
  bool isRadio = false;
  std::vector<uint32_t> channelUniqueIds;
};

struct EmbyProgram {
  std::string embyId;
  uint32_t uniqueBroadcastId = 0;
  std::string channelEmbyId;
  uint32_t channelUniqueId = 0;

  std::string title;
  std::string episodeTitle;
  std::string originalTitle;
  std::string overview;
  std::time_t startTime = 0;
  std::time_t endTime = 0;

  int seasonNumber = -1;  // -1 maps to EPG_TAG_INVALID_SERIES_EPISODE
  int episodeNumber = -1; // -1 maps to EPG_TAG_INVALID_SERIES_EPISODE
  int year = 0;
  std::string firstAired;
  std::string iconUrl;

  std::vector<std::string> genres;
  int genreType = 0;
  int genreSubType = 0;
  std::string genreDescription;

  bool isSeries = false;
  bool isLive = false;
  bool isPremiere = false;
  bool isRepeat = false;
};

struct EmbyPlaybackInfo {
  std::string itemId;
  std::string playSessionId;
  std::string mediaSourceId;
  std::string liveStreamId;
  std::string streamUrl;
  bool isHls = false;
  std::string container;
};

} // namespace emby

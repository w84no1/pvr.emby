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
  bool isTranscoding = false;
  bool isInProgressRecording = false;
  int64_t fileSizeBytes = -1;
  int durationSec = 0;
  std::string container;
};

enum class EmbyTimerStatus {
  New = 0,
  InProgress = 1,
  Completed = 2,
  Cancelled = 3,
  ConflictedOk = 4,
  ConflictedNotOk = 5,
  Error = 6
};

struct EmbyRecording {
  std::string embyId;
  std::string title;
  std::string episodeTitle;
  std::string seriesName;
  std::string overview;

  std::string channelEmbyId;
  int channelUniqueId = -1; // -1 maps to PVR_RECORDING_VALUE_NOT_AVAILABLE
  std::string channelName;
  bool isRadio = false;

  std::time_t startTime = 0;
  int durationSec = 0;
  int seasonNumber = -1;
  int episodeNumber = -1;
  int year = 0;
  std::string firstAired;

  int genreType = 0;
  int genreSubType = 0;
  std::string genreDescription;

  std::string iconUrl;
  std::string thumbnailUrl;
  std::string fanartUrl;

  int playCount = 0;
  int lastPlayedPositionSec = 0;
  int64_t sizeInBytes = -1;

  bool isInProgress = false;
  bool isSeries = false;
  bool isLive = false;
  bool isPremiere = false;
};

struct EmbyTimer {
  std::string embyId;
  uint32_t clientIndex = 0;
  std::string seriesTimerEmbyId;
  uint32_t parentClientIndex = 0;

  std::string programEmbyId;
  uint32_t epgUid = 0;
  std::string channelEmbyId;
  int channelUniqueId = -1;

  std::string title;
  std::string summary;
  std::time_t startTime = 0;
  std::time_t endTime = 0;

  int prePaddingSec = 0;
  int postPaddingSec = 0;
  EmbyTimerStatus status = EmbyTimerStatus::New;
  int priority = 0;
  std::string keepUntil;
};

struct EmbySeriesTimer {
  std::string embyId;
  uint32_t clientIndex = 0;

  std::string channelEmbyId;
  int channelUniqueId = -1; // -1 maps to PVR_TIMER_ANY_CHANNEL

  std::string title;
  std::string summary;
  std::time_t startTime = 0;
  std::time_t endTime = 0;

  bool recordAnyChannel = false;
  bool recordAnyTime = true;
  bool recordNewOnly = false;
  unsigned int weekdaysMask = 0; // PVR_WEEKDAY_* bitmask (Mon=1<<0..Sun=1<<6)

  int prePaddingSec = 0;
  int postPaddingSec = 0;
  int keepUpTo = 0;
  int priority = 0;
  std::string programEmbyId;
};

} // namespace emby

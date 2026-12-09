#pragma once

#include "core/EmbyApiClient.h"
#include "core/EmbyModels.h"
#include "core/IdMapper.h"

#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace emby {

class DvrManager {
public:
  bool RefreshRecordings(EmbyApiClient& api, const IdMapper& idMapper);
  bool RefreshTimers(EmbyApiClient& api, const IdMapper& idMapper);
  void RefreshAll(EmbyApiClient& api, const IdMapper& idMapper);

  int GetRecordingCount() const;
  std::vector<EmbyRecording> GetRecordings() const;
  std::optional<EmbyRecording> FindRecording(const std::string& embyId) const;

  int GetTotalTimerCount() const;
  std::vector<EmbyTimer> GetTimers() const;
  std::vector<EmbySeriesTimer> GetSeriesTimers() const;

  std::optional<EmbyTimer> FindTimerByClientIndex(uint32_t clientIndex) const;
  std::optional<EmbySeriesTimer> FindSeriesTimerByClientIndex(uint32_t clientIndex) const;

private:
  void CrossLinkInProgressLocked();

  mutable std::shared_mutex m_mutex;
  std::vector<EmbyRecording> m_recordings;
  std::vector<EmbyTimer> m_timers;
  std::vector<EmbySeriesTimer> m_seriesTimers;
};

} // namespace emby

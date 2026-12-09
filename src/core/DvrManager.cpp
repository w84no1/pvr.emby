#include "core/DvrManager.h"

#include <unordered_set>

namespace emby {

void DvrManager::CrossLinkInProgressLocked() {
  std::unordered_set<int> activeChannelUids;
  for (const auto& t : m_timers) {
    if (t.status == EmbyTimerStatus::InProgress && t.channelUniqueId > 0) {
      activeChannelUids.insert(t.channelUniqueId);
    }
  }
  const std::time_t now = std::time(nullptr);
  for (auto& rec : m_recordings) {
    if (!rec.isInProgress && rec.channelUniqueId > 0 &&
        activeChannelUids.count(rec.channelUniqueId) > 0 && rec.startTime > 0 &&
        now >= rec.startTime &&
        (rec.durationSec <= 0 || now <= rec.startTime + rec.durationSec + 600)) {
      rec.isInProgress = true;
    }
  }
}

bool DvrManager::RefreshRecordings(EmbyApiClient& api, const IdMapper& idMapper) {
  std::vector<EmbyRecording> fetched;
  if (!api.GetRecordings(idMapper, fetched)) {
    return false;
  }
  std::unique_lock<std::shared_mutex> lock(m_mutex);
  m_recordings = std::move(fetched);
  CrossLinkInProgressLocked();
  return true;
}

bool DvrManager::RefreshTimers(EmbyApiClient& api, const IdMapper& idMapper) {
  std::vector<EmbyTimer> timers;
  std::vector<EmbySeriesTimer> seriesTimers;
  const bool okTimers = api.GetTimers(idMapper, timers);
  const bool okSeries = api.GetSeriesTimers(idMapper, seriesTimers);
  if (!okTimers && !okSeries) {
    return false;
  }

  std::unique_lock<std::shared_mutex> lock(m_mutex);
  if (okTimers) {
    m_timers = std::move(timers);
  }
  if (okSeries) {
    m_seriesTimers = std::move(seriesTimers);
  }
  CrossLinkInProgressLocked();
  return true;
}

void DvrManager::RefreshAll(EmbyApiClient& api, const IdMapper& idMapper) {
  RefreshTimers(api, idMapper);
  RefreshRecordings(api, idMapper);
}

int DvrManager::GetRecordingCount() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return static_cast<int>(m_recordings.size());
}

std::vector<EmbyRecording> DvrManager::GetRecordings() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return m_recordings;
}

std::optional<EmbyRecording> DvrManager::FindRecording(const std::string& embyId) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  for (const auto& rec : m_recordings) {
    if (rec.embyId == embyId) {
      return rec;
    }
  }
  return std::nullopt;
}

int DvrManager::GetTotalTimerCount() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return static_cast<int>(m_timers.size() + m_seriesTimers.size());
}

std::vector<EmbyTimer> DvrManager::GetTimers() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return m_timers;
}

std::vector<EmbySeriesTimer> DvrManager::GetSeriesTimers() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return m_seriesTimers;
}

std::optional<EmbyTimer> DvrManager::FindTimerByClientIndex(uint32_t clientIndex) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  for (const auto& t : m_timers) {
    if (t.clientIndex == clientIndex) {
      return t;
    }
  }
  return std::nullopt;
}

std::optional<EmbySeriesTimer> DvrManager::FindSeriesTimerByClientIndex(
    uint32_t clientIndex) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  for (const auto& st : m_seriesTimers) {
    if (st.clientIndex == clientIndex) {
      return st;
    }
  }
  return std::nullopt;
}

} // namespace emby

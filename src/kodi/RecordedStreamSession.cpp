#include "kodi/RecordedStreamSession.h"

#include <algorithm>
#include <chrono>
#ifndef _WIN32
#include <sys/types.h>
#endif

namespace emby {

RecordedStreamSession::RecordedStreamSession(EmbyApiClient& api,
                                             const IdMapper& idMapper,
                                             ILogger& logger)
    : m_api(api), m_idMapper(idMapper), m_logger(logger) {}

RecordedStreamSession::~RecordedStreamSession() {
  Close();
}

bool RecordedStreamSession::OpenFileAtOffsetLocked(int64_t offset) {
  if (m_file.IsOpen()) {
    m_file.Close();
  }

  if (!m_file.CURLCreate(m_info.streamUrl)) {
    return false;
  }

  for (const auto& [name, value] : m_authHeaders) {
    m_file.CURLAddOption(ADDON_CURL_OPTION_HEADER, name, value);
  }
  if (m_timeoutSeconds > 0) {
    m_file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "connection-timeout",
                         std::to_string(m_timeoutSeconds));
  }
  if (!m_verifySsl) {
    m_file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "verifypeer", "false");
  }
  m_file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "seekable", "1");

  if (!m_file.CURLOpen(ADDON_READ_NO_CACHE | ADDON_READ_AUDIO_VIDEO)) {
    m_file.Close();
    return false;
  }

  const int64_t len = m_file.GetLength();
  if (len > 0) {
    m_knownLength = std::max(m_knownLength, len);
  }

  if (offset > 0) {
    const int64_t seeked = m_file.Seek(offset, SEEK_SET);
    if (seeked < 0) {
      return false;
    }
  }
  return true;
}

bool RecordedStreamSession::Open(const EmbyPlaybackInfo& info,
                                 const std::map<std::string, std::string>& authHeaders,
                                 int timeoutSeconds,
                                 bool verifySsl,
                                 int64_t knownSizeBytes,
                                 int durationSec,
                                 std::time_t recordingStartTime) {
  Close();

  if (info.streamUrl.empty()) {
    m_logger.Error("RecordedStreamSession::Open called with empty streamUrl");
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_info = info;
    m_authHeaders = authHeaders;
    m_timeoutSeconds = timeoutSeconds;
    m_verifySsl = verifySsl;
    m_readPos = 0;
    m_knownLength = std::max<int64_t>(knownSizeBytes, info.fileSizeBytes);
    m_durationSec = std::max(durationSec, info.durationSec);
    m_recordingStartTime = recordingStartTime;
    m_stop.store(false);
    m_paused.store(false);
    m_isInProgress.store(info.isInProgressRecording);

    if (!OpenFileAtOffsetLocked(0)) {
      m_logger.Error("CURLOpen failed for Emby recording stream");
      m_open = false;
      return false;
    }
    m_open = true;
  }

  m_heartbeatThread = std::thread(&RecordedStreamSession::HeartbeatLoop, this);
  return true;
}

int RecordedStreamSession::Read(unsigned char* buffer, unsigned int size) {
  if (!buffer || size == 0) {
    return -1;
  }

  auto lastRefresh = std::chrono::steady_clock::now() - std::chrono::seconds(5);
  auto noGrowthStart = std::chrono::steady_clock::now();
  bool waitingForGrowth = false;

  std::unique_lock<std::mutex> lock(m_mutex);
  while (true) {
    if (!m_open || m_stop.load()) {
      return -1;
    }

    if (m_file.IsOpen()) {
      const ssize_t bytesRead = m_file.Read(buffer, size);
      if (bytesRead > 0) {
        m_readPos += static_cast<int64_t>(bytesRead);
        if (m_readPos > m_knownLength) {
          m_knownLength = m_readPos;
        }
        return static_cast<int>(bytesRead);
      }
    }

    // Completed recording reached true EOF.
    if (!m_isInProgress.load()) {
      return 0;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!waitingForGrowth) {
      waitingForGrowth = true;
      noGrowthStart = now;
    }

    if (now - lastRefresh >= std::chrono::milliseconds(1500)) {
      lastRefresh = now;
      const std::string itemId = m_info.itemId;
      lock.unlock();
      const auto updated = m_api.GetRecording(itemId, m_idMapper);
      lock.lock();
      if (!m_open || m_stop.load()) {
        return -1;
      }
      if (updated.has_value()) {
        m_isInProgress.store(updated->isInProgress);
        if (updated->sizeInBytes > m_knownLength) {
          m_knownLength = updated->sizeInBytes;
          noGrowthStart = std::chrono::steady_clock::now();
        }
        if (updated->durationSec > 0) {
          m_durationSec = updated->durationSec;
        }
        if (updated->startTime > 0 && m_recordingStartTime <= 0) {
          m_recordingStartTime = updated->startTime;
        }
      }
    }

    // Close and re-open at m_readPos so HTTP Content-Length snapshot updates for growing recordings.
    const int64_t resumePos = m_readPos;
    m_waitCv.wait_for(lock, std::chrono::milliseconds(250), [this]() { return m_stop.load(); });

    if (!m_open || m_stop.load()) {
      return -1;
    }

    if (OpenFileAtOffsetLocked(resumePos)) {
      if (m_knownLength > resumePos) {
        noGrowthStart = std::chrono::steady_clock::now();
      }
      continue;
    }

    if (!m_isInProgress.load() ||
        (std::chrono::steady_clock::now() - noGrowthStart) > std::chrono::seconds(15)) {
      return 0;
    }
  }
}

int64_t RecordedStreamSession::Seek(int64_t position, int whence) {
  std::unique_lock<std::mutex> lock(m_mutex);
  if (!m_open || m_stop.load()) {
    return -1;
  }

  int64_t target = 0;
  int64_t curLen = std::max<int64_t>(m_knownLength, m_readPos);
  if (whence == SEEK_SET) {
    target = position;
  } else if (whence == SEEK_CUR) {
    target = m_readPos + position;
  } else if (whence == SEEK_END) {
    if (curLen < 0) {
      return -1;
    }
    target = curLen + position;
  } else {
    return -1;
  }

  if (target < 0) {
    return -1;
  }

  if (m_isInProgress.load() && whence == SEEK_SET && target > curLen) {
    const std::string itemId = m_info.itemId;
    lock.unlock();
    const auto updated = m_api.GetRecording(itemId, m_idMapper);
    lock.lock();
    if (!m_open || m_stop.load()) {
      return -1;
    }
    if (updated.has_value()) {
      m_isInProgress.store(updated->isInProgress);
      if (updated->sizeInBytes > m_knownLength) {
        m_knownLength = updated->sizeInBytes;
      }
      if (updated->durationSec > 0) {
        m_durationSec = updated->durationSec;
      }
      if (updated->startTime > 0 && m_recordingStartTime <= 0) {
        m_recordingStartTime = updated->startTime;
      }
    }
    curLen = std::max<int64_t>(m_knownLength, m_readPos);
  }

  if (curLen >= 0 && target > curLen) {
    target = curLen;
  }

  if (m_file.IsOpen()) {
    const int64_t res = m_file.Seek(target, SEEK_SET);
    if (res >= 0) {
      m_readPos = res;
      return m_readPos;
    }
  }

  if (!OpenFileAtOffsetLocked(target)) {
    return -1;
  }
  m_readPos = target;
  return m_readPos;
}

int64_t RecordedStreamSession::Length() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return std::max<int64_t>(m_knownLength, m_readPos);
}

bool RecordedStreamSession::GetStreamTimes(StreamTimes& outTimes) const {
  std::lock_guard<std::mutex> lock(m_mutex);
  if (!m_open) {
    return false;
  }

  int64_t durationSec = m_durationSec;
  if (m_isInProgress.load() && m_recordingStartTime > 0) {
    const int64_t elapsed = static_cast<int64_t>(std::time(nullptr) - m_recordingStartTime);
    if (elapsed > 0) {
      durationSec = elapsed;
    }
  }
  if (durationSec <= 0) {
    return false;
  }

  outTimes.startTime = 0;
  outTimes.ptsStart = 0;
  outTimes.ptsBegin = 0;
  outTimes.ptsEnd = durationSec * 1000000LL;
  return true;
}

void RecordedStreamSession::SetPaused(bool paused) {
  m_paused.store(paused);
}

void RecordedStreamSession::Close() {
  EmbyPlaybackInfo stopInfo;
  bool shouldReport = false;

  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_open && !m_heartbeatThread.joinable()) {
      return;
    }
    m_stop.store(true);
    m_open = false;
    stopInfo = m_info;
    shouldReport = !stopInfo.itemId.empty();
  }

  m_waitCv.notify_all();
  m_hbCv.notify_all();

  if (m_heartbeatThread.joinable()) {
    m_heartbeatThread.join();
  }

  {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_file.IsOpen()) {
      m_file.Close();
    }
  }

  if (shouldReport) {
    m_api.ReportPlaybackStopped(stopInfo, 0);
    if (stopInfo.isTranscoding && !stopInfo.playSessionId.empty()) {
      m_api.StopActiveEncoding(stopInfo.playSessionId);
    }
  }
}

bool RecordedStreamSession::IsOpen() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_open;
}

void RecordedStreamSession::HeartbeatLoop() {
  if (!m_stop.load()) {
    m_api.ReportPlaybackStart(m_info, 0);
  }

  while (!m_stop.load()) {
    std::unique_lock<std::mutex> lock(m_hbMutex);
    m_hbCv.wait_for(lock, std::chrono::seconds(30), [this]() { return m_stop.load(); });
    if (m_stop.load()) {
      break;
    }
    lock.unlock();

    if (!m_info.itemId.empty()) {
      m_api.ReportPlaybackProgress(m_info, m_paused.load(), 0);
    }
  }
}

} // namespace emby

#include "kodi/LiveStreamSession.h"

#include <algorithm>
#include <array>
#include <chrono>
#ifndef _WIN32
#include <sys/types.h>
#endif

namespace emby {

LiveStreamSession::LiveStreamSession(EmbyApiClient& api, ILogger& logger)
    : m_api(api), m_logger(logger) {}

LiveStreamSession::~LiveStreamSession() {
  Close();

  std::vector<CleanupTask> pending;
  {
    std::lock_guard<std::mutex> lock(m_cleanupMutex);
    pending = std::move(m_cleanupTasks);
  }
  for (auto& task : pending) {
    if (task.thread.joinable()) {
      task.thread.join();
    }
  }
}

std::shared_ptr<LiveStreamSession::StreamHandle> LiveStreamSession::SnapshotActive() const {
  std::lock_guard<std::mutex> lock(m_activeMutex);
  return m_active;
}

void LiveStreamSession::ReapFinishedCleanupLocked() {
  auto it = m_cleanupTasks.begin();
  while (it != m_cleanupTasks.end()) {
    if (it->done && it->done->load()) {
      if (it->thread.joinable()) {
        it->thread.join();
      }
      it = m_cleanupTasks.erase(it);
    } else {
      ++it;
    }
  }
}

bool LiveStreamSession::Open(const EmbyPlaybackInfo& info,
                             const std::map<std::string, std::string>& authHeaders,
                             int timeoutSeconds,
                             bool verifySsl,
                             bool enableTimeshift,
                             const std::filesystem::path& timeshiftDir,
                             int timeshiftMaxMb) {
  Close();

  if (info.streamUrl.empty()) {
    m_logger.Error("LiveStreamSession::Open called with empty streamUrl");
    return false;
  }

  auto handle = std::make_shared<StreamHandle>();
  handle->info = info;

  if (enableTimeshift && !timeshiftDir.empty()) {
    const int64_t maxBytes = static_cast<int64_t>(std::max(128, timeshiftMaxMb)) * 1024LL * 1024LL;
    auto buf = std::make_shared<TimeshiftBuffer>(timeshiftDir, maxBytes);
    if (buf->Open()) {
      handle->buffer = std::move(buf);
      handle->timeshiftActive = true;
    } else {
      m_logger.Warning("Failed to initialize timeshift buffer directory; falling back to direct stream");
    }
  }

  if (!handle->file.CURLCreate(info.streamUrl)) {
    m_logger.Error("CURLCreate failed for live stream URL");
    if (handle->buffer) {
      handle->buffer->Close();
    }
    return false;
  }

  for (const auto& [name, value] : authHeaders) {
    handle->file.CURLAddOption(ADDON_CURL_OPTION_HEADER, name, value);
  }
  if (timeoutSeconds > 0) {
    handle->file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "connection-timeout",
                               std::to_string(timeoutSeconds));
  }
  if (!verifySsl) {
    handle->file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "verifypeer", "false");
  }
  handle->file.CURLAddOption(ADDON_CURL_OPTION_PROTOCOL, "seekable", "0");

  const unsigned int flags =
      ADDON_READ_NO_CACHE | ADDON_READ_TRUNCATED | ADDON_READ_AUDIO_VIDEO;
  if (!handle->file.CURLOpen(flags)) {
    m_logger.Error("CURLOpen failed for Emby live stream");
    handle->file.Close();
    if (handle->buffer) {
      handle->buffer->Close();
    }
    m_api.ReportPlaybackStopped(info);
    return false;
  }

  {
    std::lock_guard<std::mutex> lock(m_activeMutex);
    m_active = handle;
  }

  if (handle->timeshiftActive) {
    handle->readerThread = std::thread(&LiveStreamSession::ReaderLoop, this, handle);
  }
  handle->heartbeatThread = std::thread(&LiveStreamSession::HeartbeatLoop, this, handle);
  return true;
}

int LiveStreamSession::Read(unsigned char* buffer, unsigned int size) {
  if (!buffer || size == 0) {
    return -1;
  }

  const auto handle = SnapshotActive();
  if (!handle) {
    return -1;
  }

  if (handle->buffer) {
    return handle->buffer->Read(buffer, size);
  }

  std::lock_guard<std::mutex> lock(handle->directFileMutex);
  if (!handle->file.IsOpen()) {
    return -1;
  }
  const ssize_t bytesRead = handle->file.Read(buffer, size);
  if (bytesRead < 0) {
    return -1;
  }
  return static_cast<int>(bytesRead);
}

int64_t LiveStreamSession::Seek(int64_t position, int whence) {
  const auto handle = SnapshotActive();
  if (handle && handle->buffer) {
    return handle->buffer->Seek(position, whence);
  }
  return -1;
}

int64_t LiveStreamSession::Length() const {
  const auto handle = SnapshotActive();
  if (handle && handle->buffer) {
    return handle->buffer->Length();
  }
  return -1;
}

void LiveStreamSession::SetPaused(bool paused) {
  if (const auto handle = SnapshotActive()) {
    handle->paused.store(paused);
  }
}

bool LiveStreamSession::CanPause() const {
  return IsTimeshiftActive();
}

bool LiveStreamSession::CanSeek() const {
  return IsTimeshiftActive();
}

bool LiveStreamSession::IsRealTime() const {
  const auto handle = SnapshotActive();
  if (handle && handle->buffer) {
    return !handle->paused.load() && handle->buffer->IsNearLiveEdge();
  }
  return true;
}

bool LiveStreamSession::GetStreamTimes(TimeshiftBuffer::StreamTimes& outTimes) const {
  const auto handle = SnapshotActive();
  if (handle && handle->buffer) {
    outTimes = handle->buffer->GetStreamTimes();
    return true;
  }
  return false;
}

bool LiveStreamSession::IsTimeshiftActive() const {
  const auto handle = SnapshotActive();
  return handle && handle->timeshiftActive && handle->buffer != nullptr;
}

void LiveStreamSession::Close() {
  std::shared_ptr<StreamHandle> old;
  {
    std::lock_guard<std::mutex> lock(m_activeMutex);
    old = std::move(m_active);
  }
  if (!old) {
    return;
  }

  old->stop.store(true);
  if (old->buffer) {
    old->buffer->Close();
  }
  old->hbCv.notify_all();

  auto doneFlag = std::make_shared<std::atomic<bool>>(false);
  std::thread cleaner([this, old, doneFlag]() {
    if (old->heartbeatThread.joinable()) {
      old->heartbeatThread.join();
    }
    if (old->readerThread.joinable()) {
      old->readerThread.join();
    }
    {
      std::lock_guard<std::mutex> lock(old->directFileMutex);
      if (old->file.IsOpen()) {
        old->file.Close();
      }
    }
    old->buffer.reset();
    if (!old->info.itemId.empty() || !old->info.liveStreamId.empty()) {
      m_api.ReportPlaybackStopped(old->info);
    }
    if ((old->info.isTranscoding || old->info.isHls) && !old->info.playSessionId.empty()) {
      m_api.StopActiveEncoding(old->info.playSessionId);
    }
    doneFlag->store(true);
  });

  std::lock_guard<std::mutex> lock(m_cleanupMutex);
  ReapFinishedCleanupLocked();
  m_cleanupTasks.push_back(CleanupTask{doneFlag, std::move(cleaner)});
}

bool LiveStreamSession::IsOpen() const {
  const auto handle = SnapshotActive();
  if (!handle) {
    return false;
  }
  if (handle->timeshiftActive) {
    return !handle->stop.load();
  }
  std::lock_guard<std::mutex> lock(handle->directFileMutex);
  return handle->file.IsOpen();
}

void LiveStreamSession::ReaderLoop(const std::shared_ptr<StreamHandle>& handle) {
  std::array<unsigned char, 32768> chunk{};
  while (!handle->stop.load()) {
    if (!handle->file.IsOpen()) {
      break;
    }
    const ssize_t bytesRead = handle->file.Read(chunk.data(), chunk.size());
    if (bytesRead <= 0 || handle->stop.load()) {
      break;
    }
    if (!handle->buffer || !handle->buffer->Write(chunk.data(), static_cast<std::size_t>(bytesRead))) {
      break;
    }
  }

  if (handle->buffer) {
    handle->buffer->MarkEof();
  }
}

void LiveStreamSession::HeartbeatLoop(const std::shared_ptr<StreamHandle>& handle) {
  if (!handle->stop.load()) {
    m_api.ReportPlaybackStart(handle->info);
  }

  while (!handle->stop.load()) {
    std::unique_lock<std::mutex> lock(handle->hbMutex);
    handle->hbCv.wait_for(lock, std::chrono::seconds(30),
                          [&handle]() { return handle->stop.load(); });
    if (handle->stop.load()) {
      break;
    }
    lock.unlock();

    if (!handle->info.itemId.empty()) {
      m_api.ReportPlaybackProgress(handle->info, handle->paused.load());
    }
  }
}

} // namespace emby

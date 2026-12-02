#pragma once

#include "core/EmbyApiClient.h"
#include "core/EmbyModels.h"
#include "core/ILogger.h"
#include "core/TimeshiftBuffer.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace emby {

class ATTR_DLL_LOCAL LiveStreamSession {
public:
  LiveStreamSession(EmbyApiClient& api, ILogger& logger);
  ~LiveStreamSession();

  LiveStreamSession(const LiveStreamSession&) = delete;
  LiveStreamSession& operator=(const LiveStreamSession&) = delete;

  bool Open(const EmbyPlaybackInfo& info,
            const std::map<std::string, std::string>& authHeaders,
            int timeoutSeconds,
            bool verifySsl,
            bool enableTimeshift,
            const std::filesystem::path& timeshiftDir,
            int timeshiftMaxMb);

  int Read(unsigned char* buffer, unsigned int size);
  int64_t Seek(int64_t position, int whence);
  int64_t Length() const;

  void SetPaused(bool paused);
  bool CanPause() const;
  bool CanSeek() const;
  bool IsRealTime() const;
  bool GetStreamTimes(TimeshiftBuffer::StreamTimes& outTimes) const;
  bool IsTimeshiftActive() const;

  void Close();
  bool IsOpen() const;

private:
  struct StreamHandle {
    EmbyPlaybackInfo info;
    kodi::vfs::CFile file;
    std::mutex directFileMutex;
    std::shared_ptr<TimeshiftBuffer> buffer;
    bool timeshiftActive = false;

    std::atomic<bool> stop{false};
    std::atomic<bool> paused{false};

    std::thread readerThread;
    std::mutex hbMutex;
    std::condition_variable hbCv;
    std::thread heartbeatThread;
  };

  struct CleanupTask {
    std::shared_ptr<std::atomic<bool>> done;
    std::thread thread;
  };

  std::shared_ptr<StreamHandle> SnapshotActive() const;
  void ReaderLoop(const std::shared_ptr<StreamHandle>& handle);
  void HeartbeatLoop(const std::shared_ptr<StreamHandle>& handle);
  void ReapFinishedCleanupLocked();

  EmbyApiClient& m_api;
  ILogger& m_logger;

  mutable std::mutex m_activeMutex;
  std::shared_ptr<StreamHandle> m_active;

  std::mutex m_cleanupMutex;
  std::vector<CleanupTask> m_cleanupTasks;
};

} // namespace emby

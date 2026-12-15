#pragma once

#include "core/EmbyApiClient.h"
#include "core/EmbyModels.h"
#include "core/ILogger.h"
#include "core/IdMapper.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <kodi/AddonBase.h>
#include <kodi/Filesystem.h>
#include <map>
#include <mutex>
#include <thread>

namespace emby {

class ATTR_DLL_LOCAL RecordedStreamSession {
public:
  struct StreamTimes {
    std::time_t startTime = 0;
    int64_t ptsStart = 0;
    int64_t ptsBegin = 0;
    int64_t ptsEnd = 0;
  };

  RecordedStreamSession(EmbyApiClient& api, const IdMapper& idMapper, ILogger& logger);
  ~RecordedStreamSession();

  RecordedStreamSession(const RecordedStreamSession&) = delete;
  RecordedStreamSession& operator=(const RecordedStreamSession&) = delete;

  bool Open(const EmbyPlaybackInfo& info,
            const std::map<std::string, std::string>& authHeaders,
            int timeoutSeconds,
            bool verifySsl,
            int64_t knownSizeBytes,
            int durationSec = 0,
            std::time_t recordingStartTime = 0);

  int Read(unsigned char* buffer, unsigned int size);
  int64_t Seek(int64_t position, int whence);
  int64_t Length() const;
  bool GetStreamTimes(StreamTimes& outTimes) const;

  void SetPaused(bool paused);
  void Close();
  bool IsOpen() const;

private:
  bool OpenFileAtOffsetLocked(int64_t offset);
  void HeartbeatLoop();

  EmbyApiClient& m_api;
  const IdMapper& m_idMapper;
  ILogger& m_logger;

  mutable std::mutex m_mutex;
  std::condition_variable m_waitCv;

  EmbyPlaybackInfo m_info;
  std::map<std::string, std::string> m_authHeaders;
  int m_timeoutSeconds = 15;
  bool m_verifySsl = true;

  kodi::vfs::CFile m_file;
  bool m_open = false;
  int64_t m_readPos = 0;
  int64_t m_knownLength = -1;
  int m_durationSec = 0;
  std::time_t m_recordingStartTime = 0;

  std::atomic<bool> m_stop{false};
  std::atomic<bool> m_paused{false};
  std::atomic<bool> m_isInProgress{false};

  std::mutex m_hbMutex;
  std::condition_variable m_hbCv;
  std::thread m_heartbeatThread;
};

} // namespace emby

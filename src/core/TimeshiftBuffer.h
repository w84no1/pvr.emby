#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace emby {

/**
 * Thread-safe, disk-backed segmented ring buffer for Live TV timeshifting
 * (Pause, Rewind, Fast-Forward) with a circular RAM hot-tail cache so live
 * playback and FFmpeg probing incur zero disk/FUSE read or flush syscalls.
 */
class TimeshiftBuffer {
public:
  struct StreamTimes {
    std::time_t startTime = 0;
    int64_t ptsStart = 0;
    int64_t ptsBegin = 0;
    int64_t ptsEnd = 0;
  };

  TimeshiftBuffer(std::filesystem::path bufferDir,
                  int64_t maxBufferBytes,
                  int64_t segmentSizeBytes = 16LL * 1024 * 1024,
                  int64_t ramTailBytes = 2LL * 1024 * 1024);
  ~TimeshiftBuffer();

  TimeshiftBuffer(const TimeshiftBuffer&) = delete;
  TimeshiftBuffer& operator=(const TimeshiftBuffer&) = delete;

  bool Open();
  bool Write(const unsigned char* data, std::size_t size);
  void MarkEof();
  void Close();

  int Read(unsigned char* buffer, unsigned int size);
  int64_t Seek(int64_t offset, int whence);

  int64_t Length() const;
  int64_t EarliestOffset() const;
  int64_t ReadOffset() const;
  StreamTimes GetStreamTimes() const;
  bool IsNearLiveEdge(int64_t thresholdBytes = 2LL * 1024 * 1024) const;

  static void CleanupStaleFiles(const std::filesystem::path& bufferDir);

private:
  struct Segment {
    uint64_t index = 0;
    std::filesystem::path path;
    int64_t startByteOffset = 0;
    int64_t bytesWritten = 0;
    int64_t createdOffsetUs = 0;
  };

  int64_t ElapsedUsLocked() const;
  bool OpenNextSegmentLocked();
  bool EnsureReadSegmentLocked(uint64_t segIndex, const std::filesystem::path& segPath);
  void EvictOldSegmentsLocked();
  void DeleteAllSegmentsLocked();
  void AppendRamTailLocked(const unsigned char* data, std::size_t size);
  int ReadFromRamTailLocked(unsigned char* buffer, unsigned int size);

  std::filesystem::path m_bufferDir;
  int64_t m_maxBufferBytes;
  int64_t m_segmentSizeBytes;
  std::size_t m_ramTailCapacity;
  std::string m_sessionTag;

  mutable std::mutex m_mutex;
  std::condition_variable m_cv;

  bool m_open = false;
  bool m_eof = false;
  bool m_closed = false;

  std::time_t m_startWallTime = 0;
  std::chrono::steady_clock::time_point m_startSteady;

  int64_t m_earliestOffset = 0;
  int64_t m_writeOffset = 0;
  int64_t m_readOffset = 0;
  int64_t m_ptsBeginUs = 0;

  std::vector<unsigned char> m_ramTail;
  std::size_t m_ramWritePos = 0;
  std::size_t m_ramTailSize = 0;

  uint64_t m_nextSegIndex = 0;
  std::deque<Segment> m_segments;

  std::ofstream m_writeStream;
  bool m_writeDirty = false;
  std::ifstream m_readStream;
  bool m_hasOpenReadSeg = false;
  uint64_t m_openReadSegIndex = 0;
};

} // namespace emby

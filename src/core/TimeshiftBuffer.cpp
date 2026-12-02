#include "core/TimeshiftBuffer.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace emby {

namespace {

std::atomic<uint64_t> g_sessionCounter{1};

std::string MakeSessionTag() {
  const uint64_t seq = g_sessionCounter.fetch_add(1, std::memory_order_relaxed);
  const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
  char buf[48]{};
  std::snprintf(buf, sizeof(buf), "%llx_%llu",
                static_cast<unsigned long long>(now),
                static_cast<unsigned long long>(seq));
  return std::string(buf);
}

} // namespace

TimeshiftBuffer::TimeshiftBuffer(std::filesystem::path bufferDir,
                                 int64_t maxBufferBytes,
                                 int64_t segmentSizeBytes,
                                 int64_t ramTailBytes)
    : m_bufferDir(std::move(bufferDir)),
      m_maxBufferBytes(std::max<int64_t>(maxBufferBytes, 1024)),
      m_segmentSizeBytes(std::max<int64_t>(segmentSizeBytes, 512)),
      m_ramTailCapacity(static_cast<std::size_t>(std::max<int64_t>(0, ramTailBytes))),
      m_sessionTag(MakeSessionTag()) {}

TimeshiftBuffer::~TimeshiftBuffer() {
  Close();
}

int64_t TimeshiftBuffer::ElapsedUsLocked() const {
  if (!m_open) {
    return 0;
  }
  const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
      std::chrono::steady_clock::now() - m_startSteady);
  return std::max<int64_t>(0, elapsed.count());
}

void TimeshiftBuffer::AppendRamTailLocked(const unsigned char* data, std::size_t size) {
  if (m_ramTailCapacity == 0 || m_ramTail.empty() || size == 0) {
    return;
  }

  if (size >= m_ramTailCapacity) {
    const unsigned char* tail = data + (size - m_ramTailCapacity);
    std::memcpy(m_ramTail.data(), tail, m_ramTailCapacity);
    m_ramWritePos = 0;
    m_ramTailSize = m_ramTailCapacity;
    return;
  }

  const std::size_t firstPart = std::min(size, m_ramTailCapacity - m_ramWritePos);
  std::memcpy(m_ramTail.data() + m_ramWritePos, data, firstPart);
  if (firstPart < size) {
    std::memcpy(m_ramTail.data(), data + firstPart, size - firstPart);
  }
  m_ramWritePos = (m_ramWritePos + size) % m_ramTailCapacity;
  m_ramTailSize = std::min(m_ramTailCapacity, m_ramTailSize + size);
}

int TimeshiftBuffer::ReadFromRamTailLocked(unsigned char* buffer, unsigned int size) {
  if (m_ramTailSize == 0 || m_ramTailCapacity == 0) {
    return -1;
  }
  const int64_t ramStartOffset =
      std::max(m_earliestOffset, m_writeOffset - static_cast<int64_t>(m_ramTailSize));
  if (m_readOffset < ramStartOffset || m_readOffset >= m_writeOffset) {
    return -1;
  }

  const std::size_t avail = static_cast<std::size_t>(m_writeOffset - m_readOffset);
  const std::size_t toCopy = std::min(avail, static_cast<std::size_t>(size));
  const std::size_t distFromEnd = static_cast<std::size_t>(m_writeOffset - m_readOffset);
  const std::size_t startIdx = (m_ramWritePos + m_ramTailCapacity - distFromEnd) % m_ramTailCapacity;

  const std::size_t firstPart = std::min(toCopy, m_ramTailCapacity - startIdx);
  std::memcpy(buffer, m_ramTail.data() + startIdx, firstPart);
  if (firstPart < toCopy) {
    std::memcpy(buffer + firstPart, m_ramTail.data(), toCopy - firstPart);
  }

  m_readOffset += static_cast<int64_t>(toCopy);
  return static_cast<int>(toCopy);
}

bool TimeshiftBuffer::OpenNextSegmentLocked() {
  if (m_writeStream.is_open()) {
    m_writeStream.flush();
    m_writeStream.close();
    m_writeDirty = false;
  }

  Segment seg;
  seg.index = m_nextSegIndex++;
  seg.startByteOffset = m_writeOffset;
  seg.bytesWritten = 0;
  seg.createdOffsetUs = ElapsedUsLocked();
  seg.path = m_bufferDir / ("ts_" + m_sessionTag + "_" + std::to_string(seg.index) + ".ts");

  m_writeStream.open(seg.path, std::ios::binary | std::ios::out | std::ios::trunc);
  if (!m_writeStream.is_open()) {
    return false;
  }

  m_segments.push_back(std::move(seg));
  return true;
}

bool TimeshiftBuffer::EnsureReadSegmentLocked(uint64_t segIndex,
                                              const std::filesystem::path& segPath) {
  if (m_hasOpenReadSeg && m_openReadSegIndex == segIndex && m_readStream.is_open()) {
    return true;
  }
  if (m_readStream.is_open()) {
    m_readStream.close();
  }
  m_readStream.clear();
  m_readStream.open(segPath, std::ios::binary | std::ios::in);
  if (!m_readStream.is_open()) {
    m_hasOpenReadSeg = false;
    return false;
  }
  m_hasOpenReadSeg = true;
  m_openReadSegIndex = segIndex;
  return true;
}

void TimeshiftBuffer::EvictOldSegmentsLocked() {
  while (m_segments.size() > 1 && (m_writeOffset - m_earliestOffset) > m_maxBufferBytes) {
    const Segment& oldest = m_segments.front();
    if (m_hasOpenReadSeg && m_openReadSegIndex == oldest.index) {
      if (m_readStream.is_open()) {
        m_readStream.close();
      }
      m_hasOpenReadSeg = false;
    }

    std::error_code ec;
    std::filesystem::remove(oldest.path, ec);
    m_segments.pop_front();

    m_earliestOffset = m_segments.front().startByteOffset;
    m_ptsBeginUs = m_segments.front().createdOffsetUs;
    if (m_readOffset < m_earliestOffset) {
      m_readOffset = m_earliestOffset;
    }
  }
}

void TimeshiftBuffer::DeleteAllSegmentsLocked() {
  if (m_writeStream.is_open()) {
    m_writeStream.close();
  }
  m_writeDirty = false;
  if (m_readStream.is_open()) {
    m_readStream.close();
  }
  m_hasOpenReadSeg = false;

  std::error_code ec;
  for (const auto& seg : m_segments) {
    std::filesystem::remove(seg.path, ec);
  }
  m_segments.clear();
}

bool TimeshiftBuffer::Open() {
  std::lock_guard<std::mutex> lock(m_mutex);
  DeleteAllSegmentsLocked();

  std::error_code ec;
  std::filesystem::create_directories(m_bufferDir, ec);
  if (ec) {
    return false;
  }

  m_open = true;
  m_eof = false;
  m_closed = false;
  m_startWallTime = std::time(nullptr);
  m_startSteady = std::chrono::steady_clock::now();
  m_earliestOffset = 0;
  m_writeOffset = 0;
  m_readOffset = 0;
  m_ptsBeginUs = 0;
  m_nextSegIndex = 0;
  m_writeDirty = false;

  m_ramTail.assign(m_ramTailCapacity, 0);
  m_ramWritePos = 0;
  m_ramTailSize = 0;

  return OpenNextSegmentLocked();
}

bool TimeshiftBuffer::Write(const unsigned char* data, std::size_t size) {
  if (!data || size == 0) {
    return true;
  }

  std::lock_guard<std::mutex> lock(m_mutex);
  if (!m_open || m_closed) {
    return false;
  }

  std::size_t remaining = size;
  std::size_t srcPos = 0;

  while (remaining > 0) {
    if (m_segments.empty() || m_segments.back().bytesWritten >= m_segmentSizeBytes) {
      if (!OpenNextSegmentLocked()) {
        return false;
      }
    }

    Segment& active = m_segments.back();
    const int64_t spaceInSeg = m_segmentSizeBytes - active.bytesWritten;
    const std::size_t chunk =
        static_cast<std::size_t>(std::min<int64_t>(spaceInSeg, static_cast<int64_t>(remaining)));

    m_writeStream.write(reinterpret_cast<const char*>(data + srcPos),
                        static_cast<std::streamsize>(chunk));
    if (!m_writeStream) {
      return false;
    }

    active.bytesWritten += static_cast<int64_t>(chunk);
    m_writeOffset += static_cast<int64_t>(chunk);
    srcPos += chunk;
    remaining -= chunk;
    m_writeDirty = true;
  }

  AppendRamTailLocked(data, size);
  EvictOldSegmentsLocked();
  m_cv.notify_all();
  return true;
}

void TimeshiftBuffer::MarkEof() {
  std::lock_guard<std::mutex> lock(m_mutex);
  m_eof = true;
  if (m_writeStream.is_open() && m_writeDirty) {
    m_writeStream.flush();
    m_writeDirty = false;
  }
  m_cv.notify_all();
}

void TimeshiftBuffer::Close() {
  std::lock_guard<std::mutex> lock(m_mutex);
  m_closed = true;
  m_open = false;
  DeleteAllSegmentsLocked();
  m_ramTail.clear();
  m_ramTail.shrink_to_fit();
  m_ramWritePos = 0;
  m_ramTailSize = 0;
  m_cv.notify_all();
}

int TimeshiftBuffer::Read(unsigned char* buffer, unsigned int size) {
  if (!buffer || size == 0) {
    return -1;
  }

  std::unique_lock<std::mutex> lock(m_mutex);
  while (true) {
    if (m_closed) {
      return -1;
    }

    if (m_readOffset < m_earliestOffset) {
      m_readOffset = m_earliestOffset;
    }

    if (m_readOffset < m_writeOffset) {
      break;
    }

    if (m_eof) {
      return 0;
    }

    m_cv.wait(lock);
  }

  // Fast path: serve live edge and recent data straight from circular RAM tail
  const int ramRead = ReadFromRamTailLocked(buffer, size);
  if (ramRead > 0) {
    return ramRead;
  }

  // Cold path (user rewound past RAM tail): flush any buffered writes before disk read
  if (m_writeDirty && m_writeStream.is_open()) {
    m_writeStream.flush();
    m_writeDirty = false;
  }

  const Segment* targetSeg = nullptr;
  for (const auto& seg : m_segments) {
    const int64_t segEnd = seg.startByteOffset + seg.bytesWritten;
    if (m_readOffset >= seg.startByteOffset && m_readOffset < segEnd) {
      targetSeg = &seg;
      break;
    }
  }

  if (!targetSeg) {
    return -1;
  }

  if (!EnsureReadSegmentLocked(targetSeg->index, targetSeg->path)) {
    return -1;
  }

  const int64_t localPos = m_readOffset - targetSeg->startByteOffset;
  const int64_t segAvail = (targetSeg->startByteOffset + targetSeg->bytesWritten) - m_readOffset;
  const std::size_t toRead =
      static_cast<std::size_t>(std::min<int64_t>(segAvail, static_cast<int64_t>(size)));

  m_readStream.clear();
  m_readStream.seekg(static_cast<std::streamoff>(localPos), std::ios::beg);
  m_readStream.read(reinterpret_cast<char*>(buffer), static_cast<std::streamsize>(toRead));
  const std::streamsize got = m_readStream.gcount();
  if (got <= 0) {
    return -1;
  }

  m_readOffset += static_cast<int64_t>(got);
  return static_cast<int>(got);
}

int64_t TimeshiftBuffer::Seek(int64_t offset, int whence) {
  std::lock_guard<std::mutex> lock(m_mutex);
  if (!m_open || m_closed) {
    return -1;
  }

  int64_t target = 0;
  if (whence == SEEK_SET) {
    target = offset;
  } else if (whence == SEEK_CUR) {
    target = m_readOffset + offset;
  } else if (whence == SEEK_END) {
    target = m_writeOffset + offset;
  } else {
    return -1;
  }

  if (target < 0) {
    return -1;
  }

  target = std::clamp(target, m_earliestOffset, m_writeOffset);
  m_readOffset = target;
  m_cv.notify_all();
  return m_readOffset;
}

int64_t TimeshiftBuffer::Length() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_writeOffset;
}

int64_t TimeshiftBuffer::EarliestOffset() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_earliestOffset;
}

int64_t TimeshiftBuffer::ReadOffset() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return m_readOffset;
}

TimeshiftBuffer::StreamTimes TimeshiftBuffer::GetStreamTimes() const {
  std::lock_guard<std::mutex> lock(m_mutex);
  StreamTimes st;
  st.startTime = m_startWallTime;
  st.ptsStart = 0;
  st.ptsBegin = m_ptsBeginUs;
  st.ptsEnd = std::max(m_ptsBeginUs, ElapsedUsLocked());
  return st;
}

bool TimeshiftBuffer::IsNearLiveEdge(int64_t thresholdBytes) const {
  std::lock_guard<std::mutex> lock(m_mutex);
  return (m_writeOffset - m_readOffset) <= thresholdBytes;
}

void TimeshiftBuffer::CleanupStaleFiles(const std::filesystem::path& bufferDir) {
  std::error_code ec;
  if (!std::filesystem::exists(bufferDir, ec)) {
    return;
  }
  for (const auto& entry : std::filesystem::directory_iterator(bufferDir, ec)) {
    if (!entry.is_regular_file(ec)) {
      continue;
    }
    const std::string name = entry.path().filename().u8string();
    if (name.rfind("ts_", 0) == 0 && entry.path().extension() == ".ts") {
      std::filesystem::remove(entry.path(), ec);
    }
  }
}

} // namespace emby

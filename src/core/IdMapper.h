#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace emby {

/**
 * Deterministic non-zero 31-bit positive FNV-1a hash suitable for Kodi UIDs.
 */
uint32_t HashToUid(const std::string& key);

inline uint32_t TimerUidFromEmbyId(const std::string& id) {
  return id.empty() ? 0u : HashToUid("timer:" + id);
}

inline uint32_t SeriesTimerUidFromEmbyId(const std::string& id) {
  return id.empty() ? 0u : HashToUid("series:" + id);
}

struct ParsedChannelNumber {
  unsigned int major = 0;
  unsigned int minor = 0;
};

/**
 * Parses channel numbers such as "5", "7.1", "12-3", or " 04.2 ".
 * Returns {0, 0} for empty or non-numeric strings.
 */
ParsedChannelNumber ParseChannelNumber(const std::string& raw);

/**
 * Thread-safe bidirectional mapping between Emby IDs (channels and EPG programs)
 * and Kodi uint32_t UIDs, with deterministic hashing and collision handling.
 */
class IdMapper {
public:
  uint32_t GetOrCreateChannelUid(const std::string& embyChannelId);
  std::optional<uint32_t> FindChannelUid(const std::string& embyChannelId) const;
  std::optional<std::string> FindEmbyChannelId(uint32_t uid) const;

  uint32_t RegisterProgramId(const std::string& embyProgramId);
  std::optional<std::string> FindEmbyProgramId(uint32_t broadcastUid) const;

  void Clear();

private:
  mutable std::mutex m_mutex;
  std::unordered_map<std::string, uint32_t> m_embyToUid;
  std::unordered_map<uint32_t, std::string> m_uidToEmby;
  std::unordered_map<std::string, uint32_t> m_progEmbyToUid;
  std::unordered_map<uint32_t, std::string> m_progUidToEmby;
};

} // namespace emby

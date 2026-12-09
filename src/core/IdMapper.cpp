#include "core/IdMapper.h"

#include <cctype>
#include <cstdint>
#include <limits>

namespace emby {

uint32_t HashToUid(const std::string& key) {
  uint32_t hash = 2166136261u;
  for (unsigned char c : key) {
    hash ^= static_cast<uint32_t>(c);
    hash *= 16777619u;
  }
  hash &= 0x7FFFFFFFu;
  return hash == 0u ? 1u : hash;
}

ParsedChannelNumber ParseChannelNumber(const std::string& raw) {
  ParsedChannelNumber result;
  std::size_t i = 0;
  while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) {
    ++i;
  }
  if (i >= raw.size() || !std::isdigit(static_cast<unsigned char>(raw[i]))) {
    return result;
  }

  uint64_t majorVal = 0;
  while (i < raw.size() && std::isdigit(static_cast<unsigned char>(raw[i]))) {
    majorVal = majorVal * 10ull + static_cast<uint64_t>(raw[i] - '0');
    if (majorVal > std::numeric_limits<unsigned int>::max()) {
      majorVal = std::numeric_limits<unsigned int>::max();
    }
    ++i;
  }
  result.major = static_cast<unsigned int>(majorVal);

  if (i < raw.size() && (raw[i] == '.' || raw[i] == '-')) {
    ++i;
    if (i < raw.size() && std::isdigit(static_cast<unsigned char>(raw[i]))) {
      uint64_t minorVal = 0;
      while (i < raw.size() && std::isdigit(static_cast<unsigned char>(raw[i]))) {
        minorVal = minorVal * 10ull + static_cast<uint64_t>(raw[i] - '0');
        if (minorVal > std::numeric_limits<unsigned int>::max()) {
          minorVal = std::numeric_limits<unsigned int>::max();
        }
        ++i;
      }
      result.minor = static_cast<unsigned int>(minorVal);
    }
  }

  return result;
}

uint32_t IdMapper::GetOrCreateChannelUid(const std::string& embyChannelId) {
  if (embyChannelId.empty()) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(m_mutex);
  auto existing = m_embyToUid.find(embyChannelId);
  if (existing != m_embyToUid.end()) {
    return existing->second;
  }

  uint32_t candidate = HashToUid(embyChannelId);
  while (true) {
    if (candidate == 0u || candidate > 0x7FFFFFFFu) {
      candidate = 1u;
    }
    auto rev = m_uidToEmby.find(candidate);
    if (rev == m_uidToEmby.end()) {
      break;
    }
    ++candidate;
  }

  m_embyToUid.emplace(embyChannelId, candidate);
  m_uidToEmby.emplace(candidate, embyChannelId);
  return candidate;
}

std::optional<uint32_t> IdMapper::FindChannelUid(const std::string& embyChannelId) const {
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_embyToUid.find(embyChannelId);
  if (it == m_embyToUid.end()) {
    return std::nullopt;
  }
  return it->second;
}

std::optional<std::string> IdMapper::FindEmbyChannelId(uint32_t uid) const {
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_uidToEmby.find(uid);
  if (it == m_uidToEmby.end()) {
    return std::nullopt;
  }
  return it->second;
}

void IdMapper::Clear() {
  std::lock_guard<std::mutex> lock(m_mutex);
  m_embyToUid.clear();
  m_uidToEmby.clear();
  m_progEmbyToUid.clear();
  m_progUidToEmby.clear();
}

uint32_t IdMapper::RegisterProgramId(const std::string& embyProgramId) {
  if (embyProgramId.empty()) {
    return 0;
  }
  std::lock_guard<std::mutex> lock(m_mutex);
  auto existing = m_progEmbyToUid.find(embyProgramId);
  if (existing != m_progEmbyToUid.end()) {
    return existing->second;
  }

  uint32_t candidate = HashToUid(embyProgramId);
  while (true) {
    if (candidate == 0u || candidate > 0x7FFFFFFFu) {
      candidate = 1u;
    }
    auto rev = m_progUidToEmby.find(candidate);
    if (rev == m_progUidToEmby.end()) {
      break;
    }
    ++candidate;
  }

  m_progEmbyToUid.emplace(embyProgramId, candidate);
  m_progUidToEmby.emplace(candidate, embyProgramId);
  return candidate;
}

std::optional<std::string> IdMapper::FindEmbyProgramId(uint32_t broadcastUid) const {
  std::lock_guard<std::mutex> lock(m_mutex);
  auto it = m_progUidToEmby.find(broadcastUid);
  if (it == m_progUidToEmby.end()) {
    return std::nullopt;
  }
  return it->second;
}

} // namespace emby

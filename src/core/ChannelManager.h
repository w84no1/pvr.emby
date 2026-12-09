#pragma once

#include "core/EmbyApiClient.h"
#include "core/EmbyConfig.h"
#include "core/EmbyModels.h"
#include "core/IdMapper.h"

#include <cstdint>
#include <optional>
#include <shared_mutex>
#include <string>
#include <vector>

namespace emby {

class ChannelManager {
public:
  bool Refresh(EmbyApiClient& api, const EmbyConfig& config);

  int GetChannelCount() const;
  std::vector<EmbyChannel> GetChannels(bool radio) const;

  int GetChannelGroupCount() const;
  std::vector<EmbyChannelGroup> GetChannelGroups(bool radio) const;
  std::vector<EmbyChannel> GetChannelGroupMembers(const std::string& groupName, bool radio) const;

  std::optional<std::string> FindEmbyChannelId(uint32_t uniqueId) const;
  IdMapper& GetIdMapper() { return m_idMapper; }
  const IdMapper& GetIdMapper() const { return m_idMapper; }

private:
  IdMapper m_idMapper;
  mutable std::shared_mutex m_mutex;
  std::vector<EmbyChannel> m_tvChannels;
  std::vector<EmbyChannel> m_radioChannels;
  std::vector<EmbyChannelGroup> m_tvGroups;
  std::vector<EmbyChannelGroup> m_radioGroups;
};

} // namespace emby

#include "core/ChannelManager.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace emby {

namespace {

std::vector<EmbyChannelGroup> BuildGroupsForChannels(const std::vector<EmbyChannel>& channels,
                                                     bool isRadio,
                                                     const EmbyConfig& config) {
  std::vector<EmbyChannelGroup> groups;

  if (config.groupFavorites) {
    EmbyChannelGroup favGroup;
    favGroup.name = config.favoritesGroupName.empty() ? "Favorites" : config.favoritesGroupName;
    favGroup.isRadio = isRadio;
    for (const auto& ch : channels) {
      if (ch.isFavorite) {
        favGroup.channelUniqueIds.push_back(ch.uniqueId);
      }
    }
    if (!favGroup.channelUniqueIds.empty()) {
      groups.push_back(std::move(favGroup));
    }
  }

  if (config.groupTags) {
    std::map<std::string, std::vector<uint32_t>> tagMembers;
    for (const auto& ch : channels) {
      std::unordered_set<std::string> seenTagsForChannel;
      for (const auto& tag : ch.tags) {
        if (!tag.empty() && seenTagsForChannel.insert(tag).second) {
          tagMembers[tag].push_back(ch.uniqueId);
        }
      }
    }
    for (auto& [tagName, memberIds] : tagMembers) {
      if (config.groupFavorites && tagName == config.favoritesGroupName) {
        continue;
      }
      EmbyChannelGroup g;
      g.name = tagName;
      g.isRadio = isRadio;
      g.channelUniqueIds = std::move(memberIds);
      groups.push_back(std::move(g));
    }
  }

  return groups;
}

} // namespace

bool ChannelManager::Refresh(EmbyApiClient& api, const EmbyConfig& config) {
  std::vector<EmbyChannel> allChannels;
  if (!api.GetChannels(config.includeRadio, m_idMapper, allChannels)) {
    return false;
  }

  std::vector<EmbyChannel> tv;
  std::vector<EmbyChannel> radio;
  for (auto& ch : allChannels) {
    if (ch.isRadio) {
      radio.push_back(std::move(ch));
    } else {
      tv.push_back(std::move(ch));
    }
  }

  auto sortByChannelNum = [](const EmbyChannel& a, const EmbyChannel& b) {
    if (a.channelNumber != b.channelNumber) {
      return a.channelNumber < b.channelNumber;
    }
    if (a.subChannelNumber != b.subChannelNumber) {
      return a.subChannelNumber < b.subChannelNumber;
    }
    return a.name < b.name;
  };
  std::sort(tv.begin(), tv.end(), sortByChannelNum);
  std::sort(radio.begin(), radio.end(), sortByChannelNum);

  auto tvGroups = BuildGroupsForChannels(tv, false, config);
  auto radioGroups = BuildGroupsForChannels(radio, true, config);

  std::unique_lock<std::shared_mutex> lock(m_mutex);
  m_tvChannels = std::move(tv);
  m_radioChannels = std::move(radio);
  m_tvGroups = std::move(tvGroups);
  m_radioGroups = std::move(radioGroups);
  return true;
}

int ChannelManager::GetChannelCount() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return static_cast<int>(m_tvChannels.size() + m_radioChannels.size());
}

std::vector<EmbyChannel> ChannelManager::GetChannels(bool radio) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return radio ? m_radioChannels : m_tvChannels;
}

int ChannelManager::GetChannelGroupCount() const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return static_cast<int>(m_tvGroups.size() + m_radioGroups.size());
}

std::vector<EmbyChannelGroup> ChannelManager::GetChannelGroups(bool radio) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  return radio ? m_radioGroups : m_tvGroups;
}

std::vector<EmbyChannel> ChannelManager::GetChannelGroupMembers(const std::string& groupName,
                                                                  bool radio) const {
  std::shared_lock<std::shared_mutex> lock(m_mutex);
  const auto& groups = radio ? m_radioGroups : m_tvGroups;
  const auto& channels = radio ? m_radioChannels : m_tvChannels;

  for (const auto& g : groups) {
    if (g.name == groupName) {
      std::unordered_map<uint32_t, const EmbyChannel*> byUid;
      byUid.reserve(channels.size());
      for (const auto& ch : channels) {
        byUid.emplace(ch.uniqueId, &ch);
      }
      std::vector<EmbyChannel> members;
      members.reserve(g.channelUniqueIds.size());
      for (uint32_t uid : g.channelUniqueIds) {
        auto it = byUid.find(uid);
        if (it != byUid.end()) {
          members.push_back(*it->second);
        }
      }
      return members;
    }
  }
  return {};
}

std::optional<std::string> ChannelManager::FindEmbyChannelId(uint32_t uniqueId) const {
  return m_idMapper.FindEmbyChannelId(uniqueId);
}

} // namespace emby

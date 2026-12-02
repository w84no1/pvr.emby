#pragma once

#include <string>
#include <vector>

namespace emby {

// Matches Kodi's EPG_EVENT_CONTENTMASK_* and EPG_GENRE_USE_STRING values in pvr_epg.h.
inline constexpr int kGenreUndefined = 0x00;
inline constexpr int kGenreMovieDrama = 0x10;
inline constexpr int kGenreNewsCurrentAffairs = 0x20;
inline constexpr int kGenreShow = 0x30;
inline constexpr int kGenreSports = 0x40;
inline constexpr int kGenreChildrenYouth = 0x50;
inline constexpr int kGenreMusicBalletDance = 0x60;
inline constexpr int kGenreArtsCulture = 0x70;
inline constexpr int kGenreSocialPolitical = 0x80;
inline constexpr int kGenreEducationalScience = 0x90;
inline constexpr int kGenreLeisureHobbies = 0xA0;
inline constexpr int kGenreUseString = 0x100;

struct MappedGenre {
  int genreType = kGenreUndefined;
  int genreSubType = 0;
  std::string genreDescription;
};

MappedGenre MapEmbyGenres(const std::vector<std::string>& genres,
                          bool isMovie,
                          bool isNews,
                          bool isSports,
                          bool isKids);

} // namespace emby

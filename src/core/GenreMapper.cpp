#include "core/GenreMapper.h"

#include <algorithm>
#include <cctype>

namespace emby {

namespace {

std::string ToLower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return s;
}

bool ContainsAny(const std::string& haystack, std::initializer_list<const char*> needles) {
  for (const char* needle : needles) {
    if (haystack.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

std::string JoinGenres(const std::vector<std::string>& genres) {
  std::string out;
  for (const auto& g : genres) {
    if (g.empty()) {
      continue;
    }
    if (!out.empty()) {
      out += ", ";
    }
    out += g;
  }
  return out;
}

} // namespace

MappedGenre MapEmbyGenres(const std::vector<std::string>& genres,
                          bool isMovie,
                          bool isNews,
                          bool isSports,
                          bool isKids) {
  MappedGenre result;
  result.genreDescription = JoinGenres(genres);

  if (isSports) {
    result.genreType = kGenreSports;
    return result;
  }
  if (isNews) {
    result.genreType = kGenreNewsCurrentAffairs;
    return result;
  }
  if (isKids) {
    result.genreType = kGenreChildrenYouth;
    return result;
  }

  for (const auto& raw : genres) {
    const std::string g = ToLower(raw);
    if (ContainsAny(g, {"sport", "football", "soccer", "basketball", "baseball", "hockey",
                        "tennis", "golf", "boxing", "mma", "racing", "motorsport", "olympic"})) {
      result.genreType = kGenreSports;
      return result;
    }
    if (ContainsAny(g, {"news", "weather", "current affairs"})) {
      result.genreType = kGenreNewsCurrentAffairs;
      return result;
    }
    if (ContainsAny(g, {"kids", "children", "youth", "cartoon", "anime", "animation", "family"})) {
      result.genreType = kGenreChildrenYouth;
      return result;
    }
    if (ContainsAny(g, {"talk", "game show", "reality", "variety", "sitcom", "comedy", "soap"})) {
      result.genreType = kGenreShow;
      return result;
    }
    if (ContainsAny(g, {"music", "concert", "opera", "dance", "musical"})) {
      result.genreType = kGenreMusicBalletDance;
      return result;
    }
    if (ContainsAny(g, {"art", "culture", "literature", "religion"})) {
      result.genreType = kGenreArtsCulture;
      return result;
    }
    if (ContainsAny(g, {"politic", "business", "economics", "finance", "social"})) {
      result.genreType = kGenreSocialPolitical;
      return result;
    }
    if (ContainsAny(g, {"documentary", "science", "nature", "history", "education", "tech"})) {
      result.genreType = kGenreEducationalScience;
      return result;
    }
    if (ContainsAny(g, {"travel", "cook", "food", "home", "garden", "lifestyle", "hobby"})) {
      result.genreType = kGenreLeisureHobbies;
      return result;
    }
    if (ContainsAny(g, {"movie", "film", "drama", "action", "thriller", "horror", "sci-fi",
                        "science fiction", "fantasy", "western", "crime", "mystery", "romance",
                        "adventure"})) {
      result.genreType = kGenreMovieDrama;
      return result;
    }
  }

  if (isMovie) {
    result.genreType = kGenreMovieDrama;
    return result;
  }

  if (!result.genreDescription.empty()) {
    result.genreType = kGenreUseString;
    result.genreSubType = 0;
  }
  return result;
}

} // namespace emby

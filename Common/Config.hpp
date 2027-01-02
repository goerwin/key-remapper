#pragma once

#include <stdexcept>
#include <string>

#include "../Engine/Helpers.hpp"

namespace Config {
// The config at path with its imports resolved, as JSON. Throws when it or a
// file it imports isn't valid JSON
inline std::string resolve(std::string path) {
  return Helpers::getJsonFile(path).dump();
}

// Throws on invalid JSON or when the config doesn't have that profile
inline nlohmann::json getProfile(std::string configJson, int profileIdx) {
  auto config = nlohmann::json::parse(configJson, nullptr, true, true);
  auto profiles = config.is_object() ? config["profiles"] : nlohmann::json();
  auto profileName = "Profile " + std::to_string(profileIdx + 1);

  if (!profiles.is_array())
    throw std::runtime_error("The config has no \"profiles\" array");
  if (profileIdx < 0 || profileIdx >= (int)profiles.size())
    throw std::runtime_error(profileName + " not found");
  if (!profiles[profileIdx].is_object())
    throw std::runtime_error(profileName + " isn't an object");
  return profiles[profileIdx];
}
}  // namespace Config

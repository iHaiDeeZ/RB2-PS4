// SPDX-License-Identifier: GPL-3.0-only
// Adapted from iHaiDeeZ/Gears-of-War-2-PS4, with RB2-specific settings.
// rb2-ps4 - the game's achievements, in the quick menu and as pop-ups (achievements.cpp).

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace rex {
class Runtime;
}

namespace rb2::achievements {

struct Entry {
  uint32_t id = 0;
  std::string name;
  std::string description;         // what it was for (shown once unlocked)
  std::string locked_description;  // what to do (shown while locked; may be empty)
  uint32_t gamerscore = 0;
  bool secret = false;             // not shown while locked (the game's "show unachieved" flag clear)
  bool unlocked = false;
  uint64_t filetime = 0;           // when (Windows FILETIME, UTC)
};

// OnPreLaunchModule: listens to the SDK's achievement manager (its catalog comes from the game's own data, its unlocks
// are saved under the user data folder) and turns the SDK's own notification off for the menu's pop-up.
void Install(rex::Runtime& runtime);

// The game's achievements in its order, with their unlock state (any thread).
std::vector<Entry> List();

// "2026-11-24" for an unlock time.
std::string DateText(uint64_t filetime);

}  // namespace rb2::achievements

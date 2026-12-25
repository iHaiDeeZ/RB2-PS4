// SPDX-License-Identifier: GPL-3.0-only
// Adapted from iHaiDeeZ/Gears-of-War-2-PS4, with RB2-specific settings.
// rb2-ps4 - the game's own Xbox 360 achievements, kept on the console and shown the port's way, as in MP3-PS4
// (v00.06). MP3-PS4's mp3_ps4_achievements.cpp.
//
// The SDK does the bookkeeping: the game's achievement write (XGIUserWriteAchievements) reaches
// KernelState::UnlockAchievement, whose AchievementManager holds the catalog read from the executable's XDBF resource
// (names, descriptions, gamerscore, flags) and saves the unlocks to <user data>/achievements/<title>.toml. Here: a
// notification listener that hands each new unlock to the quick menu's pop-up (quick_menu.cpp), the SDK's own
// notification turned off (logros_aviso_en_pantalla) so there is one, and the list the menu's ACHIEVEMENTS tab shows.
// Every unlock is logged ("[achievements] unlocked"), and the catalog's size at start.

#include "achievements.h"

#include "quick_menu.h"

#include <ctime>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/runtime.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>

REXCVAR_DEFINE_BOOL(rb2_achievement_popups, true, "RB2",
                    "A pop-up when the game unlocks one of its achievements (the quick menu's style). Live");

namespace rb2::achievements {
namespace {

rex::system::KernelState* g_kernel = nullptr;
bool g_listening = false;

// XDBF achievement flags: shown in the list before it is earned.
constexpr uint32_t kShowUnachieved = 0x8;

}  // namespace

void Install(rex::Runtime& runtime) {
  g_kernel = runtime.kernel_state();
  if (!g_kernel || g_listening) return;
  g_listening = true;
  rex::cvar::SetFlagByName("logros_aviso_en_pantalla", "false");  // the menu's pop-up instead
  auto& manager = g_kernel->achievements();
  manager.RegisterNotificationCallback([](const rex::system::AchievementEvent& event) {
    REXLOG_INFO("[achievements] unlocked {:08X} \"{}\" ({} G)", event.achievement.id, event.achievement.label,
                event.achievement.gamerscore);
    if (REXCVAR_GET(rb2_achievement_popups))
      rb2::menu::ShowAchievement(event.achievement.label, event.achievement.gamerscore);
  });
  const auto list = List();
  uint32_t unlocked = 0, score = 0, total = 0;
  for (const Entry& e : list) {
    total += e.gamerscore;
    if (e.unlocked) {
      ++unlocked;
      score += e.gamerscore;
    }
  }
  REXLOG_INFO("[achievements] {} in the game's catalog, {} unlocked ({} of {} G)", list.size(), unlocked, score,
              total);
}

std::vector<Entry> List() {
  std::vector<Entry> out;
  if (!g_kernel) return out;
  const auto& manager = g_kernel->achievements();
  for (const auto& info : manager.ListAchievements()) {
    Entry e;
    e.id = info.id;
    e.name = info.label;
    e.description = info.description;
    e.locked_description = info.unachieved_description;
    e.gamerscore = info.gamerscore;
    e.secret = !(info.flags & kShowUnachieved);
    e.unlocked = manager.IsUnlocked(info.id);
    e.filetime = e.unlocked ? manager.GetUnlockTime(info.id) : 0;
    out.push_back(std::move(e));
  }
  return out;
}

std::string DateText(uint64_t filetime) {
  if (!filetime) return "";
  const int64_t unix_seconds = int64_t(filetime / 10000000ull) - 11644473600ll;
  const std::time_t t = std::time_t(unix_seconds);
  std::tm tm{};
  gmtime_r(&t, &tm);
  char text[16];
  std::strftime(text, sizeof(text), "%Y-%m-%d", &tm);
  return text;
}

}  // namespace rb2::achievements

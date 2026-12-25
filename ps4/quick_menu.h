// SPDX-License-Identifier: GPL-3.0-only
// Adapted from iHaiDeeZ/Gears-of-War-2-PS4, with RB2-specific settings.
// rb2-ps4 - the L3+R3 quick menu and the frame counter (quick_menu.cpp).

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

struct ImFontAtlas;

namespace rex::ui {
class Presenter;
class ImGuiDrawer;
class WindowedAppContext;
}  // namespace rex::ui

namespace rb2::menu {

// ReXApp::OnConfigureFonts: the menu's typefaces (Lato), baked at the sizes it draws with.
void AddFonts(ImFontAtlas* atlas);

// ReXApp::OnCreateDialogs, on the UI thread: from here L3+R3 opens the menu. Its settings are saved to 'config'.
void Attach(rex::ui::WindowedAppContext& context, rex::ui::ImGuiDrawer* drawer, std::filesystem::path config);

// At each of the game's swaps (VdSwap, the game's thread): a frame for the counter, and L3+R3.
void NoteSwap();
void SetPresenter(rex::ui::Presenter* presenter);
void Detach();
void Configure();

// An achievement's unlock pop-up (any thread; queued, shown one after another).
void ShowAchievement(const std::string& name, uint32_t gamerscore);

// The game's own "Achievements" menu item (XamShowAchievementsUI, on the game's thread): the quick menu opens on its
// ACHIEVEMENTS tab.
void ShowAchievementsList();

// The frame rate and the last second's frame times, as one line.
std::string StatsText();

// What kind of PS4 this is and its CPU clock, for the log and the ABOUT tab ("PS4 Pro, Boost Mode on").
std::string ConsoleText();

}  // namespace rb2::menu

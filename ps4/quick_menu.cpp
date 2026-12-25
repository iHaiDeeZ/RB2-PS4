// SPDX-License-Identifier: GPL-3.0-only
// Adapted from iHaiDeeZ/Gears-of-War-2-PS4, with RB2-specific settings.
// rb2-ps4 - the L3+R3 quick menu and the frame counter: settings to toggle while playing, a frame counter
// and so on.
//
// MP3-PS4's quick menu (mp3/ps4/mp3_ps4_menu.cpp, the same SDK hooks) with RB2 settings: L3+R3 opens and
// closes it, Circle closes it, the settings are saved to /data/RB2/rb2.toml on close, the game gets a neutral pad
// until the closing buttons are released, a CPU profile can start after it closes. It draws its own console-style
// panel with ImGui's draw lists:
//
//   - a side panel that slides in from the left over the dimmed game, in Lato (OFL, fonts/), baked at the sizes it is
//     drawn at with the TV's density (the SDK's ImGui canvas is 1280x720 on a 1920x1080 output, and its renderer
//     keeps a fixed font atlas, so a scaled font would be blurry);
//   - tabs (L1/R1), rows of settings moved through with the D-pad: a choice changes with left/right, a switch and an
//     action with Cross; the selected row's description below, with a "next start" tag for the settings that only
//     apply on a restart; the buttons' hints at the bottom;
//   - the frame counter in a corner: the game's frames a second (its VdSwap calls), with the frame times and a graph
//     of the last 120 in the detailed mode.
//
// The dialog exists only while the menu is open, the counter is on, or the "saved" note shows: with no dialog the
// presenter paints from the game's thread at once, with one it paints on the UI thread (presenter.cpp's paint modes).
// The L3+R3 press comes from the pad driver (PS4InputDriver::TakeMenuCombo), checked at each of the game's frames.

#include "quick_menu.h"
#include <rex/cvar.h>

#include <rex/ui/presenter.h>
#include <ps4_vk_wsi.h>
REXCVAR_DEFINE_INT32(rb2_players, 2, "RB2", "Local players").range(1, 2);
REXCVAR_DEFINE_BOOL(rb2_video_v5, false, "RB2", "PAL video settings initialized");
REXCVAR_DEFINE_INT32(rb2_video_mode, 1, "RB2", "Guest video preset").range(0, 3);
REXCVAR_DEFINE_BOOL(rb2_vsync, false, "RB2", "Force synchronization to vertical blank");

#include "achievements.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#include <ps4_kit.h>
#include <ps4_kit_diag.h>

#include <rex/input/ps4/ps4_input_driver.h>
#include <rex/logging.h>
#include <rex/ui/imgui_dialog.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/windowed_app_context.h>

#ifndef RB2_VERSION
#define RB2_VERSION "ps4"
#endif
#ifndef RB2_COMMIT
#define RB2_COMMIT "unknown"
#endif

// libkernel: 1 on a PS4 Pro (whatever mode the app runs in).
extern "C" int32_t sceKernelHasNeoMode(void);
// The SDK (vulkan/command_processor.cpp, v00.10): the swap post effect, live (0 none, 1 FXAA).
extern "C" void rex_gpu_set_swap_post_effect(int32_t effect);

REXCVAR_DEFINE_INT32(rb2_frame_counter, 0, "RB2",
                     "The frame counter: 0 = off, 1 = frames a second, 2 = with the frame times and a graph")
    .range(0, 2);
REXCVAR_DEFINE_INT32(rb2_frame_counter_corner, 0, "RB2", "The frame counter's corner: 0 = top left, 1 = top right")
    .range(0, 1);
REXCVAR_DEFINE_BOOL(rb2_auto_profile, false, "RB2",
                    "Diagnostic: once a session, the first time the game stays under rb2_auto_profile_fps for "
                    "rb2_auto_profile_s seconds, record an 8 s CPU profile of every thread (/data/RB2/profiles)");
REXCVAR_DEFINE_INT32(rb2_auto_profile_fps, 32, "RB2", "Diagnostic, rb2_auto_profile: under this many frames a second")
    .range(1, 60);
REXCVAR_DEFINE_INT32(rb2_auto_profile_s, 10, "RB2", "Diagnostic, rb2_auto_profile: for this many seconds in a row")
    .range(1, 600);
REXCVAR_DEFINE_INT32(rb2_auto_profile_draws, 400, "RB2",
                     "Diagnostic, rb2_auto_profile: only seconds whose frames average this many draws or more (the "
                     "game's busy places, not its movies and loading screens)")
    .range(0, 100000);

namespace rb2::menu {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Fonts.

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wc23-extensions"
const unsigned char kLatoRegular[] = {
#embed "fonts/Lato-Regular.ttf"
};
const unsigned char kLatoBlack[] = {
#embed "fonts/Lato-Black.ttf"
};
#pragma clang diagnostic pop

// The sizes on the 720-line canvas.
struct Fonts {
  ImFont* title = nullptr;    // Black 40, capitals and digits only
  ImFont* tab = nullptr;      // Black 15
  ImFont* row = nullptr;      // Regular 18
  ImFont* value = nullptr;    // Black 16
  ImFont* body = nullptr;     // Regular 14
  ImFont* counter = nullptr;  // Black 26
  ImFont* small = nullptr;    // Regular 12
};
Fonts g_fonts;

// The canvas's pixels on the TV (FisicoALogico in imgui_drawer.cpp: 720 logical lines on 1080).
constexpr float kDensity = 1080.0f / 720.0f;

ImFont* AddLato(ImFontAtlas* atlas, const unsigned char* data, size_t size, float pixels, const ImWchar* ranges) {
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  config.RasterizerDensity = kDensity;
  config.OversampleH = 2;
  config.OversampleV = 1;
  return atlas->AddFontFromMemoryTTF(const_cast<unsigned char*>(data), int(size), pixels, &config, ranges);
}

// ---------------------------------------------------------------------------------------------------------------------
// Frame times: the game's swaps, written on its thread, read on the UI thread.

constexpr uint32_t kRing = 256;
std::array<std::atomic<uint64_t>, kRing> g_swap_ns{};
std::atomic<uint32_t> g_swaps{0};

uint64_t NowNs() {
  return uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
          .count());
}

struct FrameStats {
  float fps = 0.0f;
  float frame_ms = 0.0f;
  float worst_ms = 0.0f;
  std::vector<float> history;  // the last frames' times, oldest first
};

FrameStats ReadStats(size_t history) {
  FrameStats stats;
  const uint32_t count = g_swaps.load(std::memory_order_acquire);
  const uint32_t have = std::min(count, kRing);
  if (have < 2) return stats;
  std::vector<uint64_t> times(have);
  for (uint32_t i = 0; i < have; ++i) {
    times[i] = g_swap_ns[(count - have + i) % kRing].load(std::memory_order_relaxed);
  }
  const uint64_t now = NowNs();
  // Frames in the last second (none if the game has not swapped for a second: a load or a stall).
  uint32_t in_second = 0;
  double sum_ms = 0.0;
  float worst = 0.0f;
  for (uint32_t i = have - 1; i > 0; --i) {
    if (times[i] < times[i - 1] || now - times[i] > 1'000'000'000ull) break;
    const float ms = float(double(times[i] - times[i - 1]) / 1e6);
    ++in_second;
    sum_ms += ms;
    worst = std::max(worst, ms);
  }
  if (in_second) {
    stats.frame_ms = float(sum_ms / in_second);
    stats.fps = stats.frame_ms > 0.0f ? 1000.0f / stats.frame_ms : 0.0f;
    stats.worst_ms = worst;
  }
  const size_t n = std::min<size_t>(history, have - 1);
  stats.history.reserve(n);
  for (size_t i = have - n; i < have; ++i) {
    stats.history.push_back(times[i] >= times[i - 1] ? float(double(times[i] - times[i - 1]) / 1e6) : 0.0f);
  }
  return stats;
}

// ---------------------------------------------------------------------------------------------------------------------
// Look: the desert orange of the game's menus.

constexpr ImU32 kPanel = IM_COL32(14, 11, 9, 246);
constexpr ImU32 kAccent = IM_COL32(204, 38, 38, 255);  // crimson (V8: orange)
constexpr ImU32 kText = IM_COL32(240, 236, 230, 255);
constexpr ImU32 kDim = IM_COL32(152, 146, 138, 255);
constexpr ImU32 kFaint = IM_COL32(82, 78, 72, 255);
constexpr ImU32 kLine = IM_COL32(255, 255, 255, 22);
constexpr ImU32 kAmber = IM_COL32(232, 190, 64, 255);
constexpr ImU32 kGood = IM_COL32(110, 226, 120, 255);
constexpr ImU32 kFair = IM_COL32(240, 206, 90, 255);
constexpr ImU32 kBad = IM_COL32(240, 104, 96, 255);

ImU32 WithAlpha(ImU32 colour, float alpha) {
  const uint32_t a = uint32_t(std::clamp(alpha, 0.0f, 1.0f) * float((colour >> IM_COL32_A_SHIFT) & 0xFF) + 0.5f);
  return (colour & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
}

ImU32 AccentAlpha(int alpha) { return (kAccent & ~IM_COL32_A_MASK) | (uint32_t(alpha) << IM_COL32_A_SHIFT); }

ImU32 FpsColour(float fps) { return fps >= 57.0f ? kGood : fps >= 28.0f ? kFair : kBad; }

float EaseOut(float t) {
  t = std::clamp(t, 0.0f, 1.0f);
  return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

ImVec2 TextSize(ImFont* font, const char* text) { return font->CalcTextSizeA(font->LegacySize, FLT_MAX, 0.0f, text); }

void Text(ImDrawList* draw, ImFont* font, ImVec2 pos, ImU32 colour, const char* text, float wrap = 0.0f) {
  draw->AddText(font, font->LegacySize, pos, colour, text, nullptr, wrap);
}

// The DualShock 4's button marks for the hints, drawn (no glyphs needed).
enum class Mark { kCross, kCircle, kDpadVertical, kDpadHorizontal };

float DrawMark(ImDrawList* draw, Mark mark, ImVec2 centre, float r, float alpha) {
  const ImU32 ring = WithAlpha(kDim, alpha);
  switch (mark) {
    case Mark::kCross: {
      draw->AddCircle(centre, r, ring, 24, 1.4f);
      const float k = r * 0.42f;
      const ImU32 c = WithAlpha(IM_COL32(124, 166, 232, 255), alpha);
      draw->AddLine(ImVec2(centre.x - k, centre.y - k), ImVec2(centre.x + k, centre.y + k), c, 1.8f);
      draw->AddLine(ImVec2(centre.x - k, centre.y + k), ImVec2(centre.x + k, centre.y - k), c, 1.8f);
      break;
    }
    case Mark::kCircle:
      draw->AddCircle(centre, r, ring, 24, 1.4f);
      draw->AddCircle(centre, r * 0.46f, WithAlpha(IM_COL32(236, 104, 104, 255), alpha), 20, 1.8f);
      break;
    case Mark::kDpadVertical:
    case Mark::kDpadHorizontal: {
      draw->AddCircle(centre, r, ring, 24, 1.4f);
      const float a = r * 0.36f, b = r * 0.62f;
      const ImU32 c = WithAlpha(kText, alpha);
      if (mark == Mark::kDpadVertical) {
        draw->AddTriangleFilled(ImVec2(centre.x, centre.y - b), ImVec2(centre.x - a, centre.y - b + a),
                                ImVec2(centre.x + a, centre.y - b + a), c);
        draw->AddTriangleFilled(ImVec2(centre.x, centre.y + b), ImVec2(centre.x + a, centre.y + b - a),
                                ImVec2(centre.x - a, centre.y + b - a), c);
      } else {
        draw->AddTriangleFilled(ImVec2(centre.x - b, centre.y), ImVec2(centre.x - b + a, centre.y + a),
                                ImVec2(centre.x - b + a, centre.y - a), c);
        draw->AddTriangleFilled(ImVec2(centre.x + b, centre.y), ImVec2(centre.x + b - a, centre.y - a),
                                ImVec2(centre.x + b - a, centre.y + a), c);
      }
      break;
    }
  }
  return r * 2.0f;
}

// A shoulder button's label in a rounded box ("L1"); returns its width.
float DrawKeyCap(ImDrawList* draw, const char* label, ImVec2 pos, float height, float alpha) {
  ImFont* font = g_fonts.small;
  const ImVec2 size = TextSize(font, label);
  const float w = std::max(height * 1.5f, size.x + height * 0.7f);
  draw->AddRect(pos, ImVec2(pos.x + w, pos.y + height), WithAlpha(kDim, alpha), height * 0.3f, 0, 1.3f);
  Text(draw, font, ImVec2(pos.x + (w - size.x) * 0.5f, pos.y + (height - size.y) * 0.5f), WithAlpha(kText, alpha),
       label);
  return w;
}

// ---------------------------------------------------------------------------------------------------------------------
// The settings.

void SetCvar(const char* name, const std::string& value) {
  if (!rex::cvar::SetFlagByName(name, value)) REXLOG_WARN("[menu] could not set {} = {}", name, value);
}

struct Row {
  enum class Kind { kChoice, kSwitch, kAction, kInfo, kEntry };  // kEntry: selectable, read-only (an achievement)
  Kind kind = Kind::kInfo;
  std::string label;
  std::string help;
  bool restart = false;              // takes effect on the next start
  std::vector<std::string> options;  // kChoice
  std::function<int()> get;          // kChoice: the option; kSwitch: 0/1
  std::function<void(int)> set;
  std::function<void()> run;  // kAction
  std::string info;           // kInfo / kEntry: the value shown
  ImU32 trophy = 0;           // kEntry: a trophy of this colour before the label (0: none)
  bool earned = false;        // kEntry: drawn bright (else dim)
};

constexpr double kProfileSeconds = 8.0;
constexpr const char* kTabs[] = {"GAME", "OVERLAY", "DIAGNOSTICS", "ACHIEVEMENTS", "ABOUT"};
constexpr int kTabCount = 5;
constexpr int kAchievementsTab = 3;
constexpr int kAboutTab = 4;

// The trophies' colours by the achievement's gamerscore (the PS4's tiers: 50+ gold, 20+ silver).
constexpr ImU32 kGold = IM_COL32(230, 186, 74, 255);
constexpr ImU32 kSilver = IM_COL32(196, 200, 210, 255);
constexpr ImU32 kBronze = IM_COL32(196, 124, 72, 255);
ImU32 TierColour(uint32_t gamerscore) { return gamerscore >= 50 ? kGold : gamerscore >= 20 ? kSilver : kBronze; }

// A trophy cup of height 2*r centred at c.
void DrawTrophy(ImDrawList* draw, ImVec2 c, float r, ImU32 colour) {
  const float w = r * 1.1f;
  draw->AddRectFilled(ImVec2(c.x - w, c.y - r), ImVec2(c.x + w, c.y + r * 0.15f), colour, w * 0.9f,
                      ImDrawFlags_RoundCornersBottom);
  draw->AddCircle(ImVec2(c.x - w, c.y - r * 0.45f), r * 0.38f, colour, 12, r * 0.18f);
  draw->AddCircle(ImVec2(c.x + w, c.y - r * 0.45f), r * 0.38f, colour, 12, r * 0.18f);
  draw->AddRectFilled(ImVec2(c.x - r * 0.16f, c.y + r * 0.1f), ImVec2(c.x + r * 0.16f, c.y + r * 0.62f), colour);
  draw->AddRectFilled(ImVec2(c.x - r * 0.62f, c.y + r * 0.62f), ImVec2(c.x + r * 0.62f, c.y + r), colour, r * 0.12f);
}

// The pad buttons that, held when the menu closes, would reach the game as a press.
constexpr ImGuiKey kHeldKeys[] = {
    ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceUp,   ImGuiKey_GamepadFaceLeft,
    ImGuiKey_GamepadDpadUp,   ImGuiKey_GamepadDpadDown,  ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    ImGuiKey_GamepadL1,       ImGuiKey_GamepadR1,        ImGuiKey_GamepadL3,       ImGuiKey_GamepadR3,
    ImGuiKey_GamepadStart,    ImGuiKey_GamepadBack,
};

bool AnyButtonDown() {
  for (const ImGuiKey key : kHeldKeys) {
    if (ImGui::IsKeyDown(key)) return true;
  }
  return false;
}

// L3+R3 presses the pad driver reports while the menu is open, or as it closes, are the menu's own.
std::atomic<bool> g_menu_owns_combo{false};
std::atomic<uint64_t> g_combo_quiet_until_ns{0};

class QuickMenu;

struct State {
  rex::ui::WindowedAppContext* context = nullptr;
  rex::ui::ImGuiDrawer* drawer = nullptr;
  std::filesystem::path config;
  QuickMenu* dialog = nullptr;  // UI thread only (made in Dialog, deleted in ReleaseLater)
};
State g_state;
rex::ui::Presenter* g_presenter = nullptr;

void ApplyScaling() {
  if (!g_presenter) return;
  using Effect = rex::ui::Presenter::GuestOutputPaintConfig::Effect;
  auto paint = g_presenter->GetGuestOutputPaintConfigFromUIThread();
  const bool fsr = rex::cvar::GetFlagByName("present_effect") == "fsr";
  REXLOG_INFO("[RB2] presenter effect {}", fsr ? "FSR 1" : "bilinear");
  paint.SetEffect(fsr ? Effect::kFsr : Effect::kBilinear);
  paint.SetFsrSharpnessReduction(float(rex::cvar::Query<double>("present_fsr_sharpness_reduction")));
  g_presenter->SetGuestOutputPaintConfigFromUIThread(paint);
}

void Open(int tab = -1);
void ReleaseLater();
QuickMenu& Dialog();


class QuickMenu final : public rex::ui::ImGuiDialog {
 public:
  explicit QuickMenu(rex::ui::ImGuiDrawer* drawer) : ImGuiDialog(drawer) {}

  // tab >= 0: open on that tab (the game's own "Achievements" item opens ACHIEVEMENTS).
  void Show(int tab = -1) {
    if (tab >= 0 && tab < kTabCount && tab != tab_) {
      tab_ = tab;
      selected_ = -1;
      first_ = 0;
    }
    if (phase_ == Phase::kOpen || phase_ == Phase::kOpening) return;
    phase_ = Phase::kOpening;
    combo_held_ = tab < 0;  // the L3+R3 that opened it is still down
    jump_ = true;
    dirty_ = false;
    g_menu_owns_combo = true;
    REXLOG_INFO("[menu] opened ({})", tab < 0 ? "L3+R3" : "the game's Achievements item");
  }

  // An achievement's pop-up, after the ones before it (UI thread).
  void PushAchievement(std::string name, uint32_t gamerscore) { popups_.push_back({std::move(name), gamerscore}); }

  // Nothing left to draw: the dialog can go.
  bool Idle() const {
    return phase_ == Phase::kClosed && REXCVAR_GET(rb2_frame_counter) <= 0 && toast_left_ <= 0.0f &&
           !PopupActive() && !start_profile_ && ps4_profile_running() == 0;
  }

 protected:
  void OnDraw(ImGuiIO& io) override {
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.1f);
    const bool combo = ImGui::IsKeyDown(ImGuiKey_GamepadL3) && ImGui::IsKeyDown(ImGuiKey_GamepadR3);
    if (combo && !combo_held_ && (phase_ == Phase::kOpen || phase_ == Phase::kOpening)) Close();
    combo_held_ = combo;

    // The slide: 0.2 s in, 0.14 s out.
    if (phase_ == Phase::kOpening) {
      open_ = std::min(1.0f, open_ + dt / 0.20f);
      if (open_ >= 1.0f) phase_ = Phase::kOpen;
    } else if (phase_ == Phase::kClosing) {
      open_ = std::max(0.0f, open_ - dt / 0.14f);
      if (open_ <= 0.0f) phase_ = AnyButtonDown() ? Phase::kReleasing : Phase::kClosed;
    } else if (phase_ == Phase::kReleasing && !AnyButtonDown()) {
      phase_ = Phase::kClosed;
    }
    if (phase_ == Phase::kClosed && g_menu_owns_combo.exchange(false)) {
      g_combo_quiet_until_ns = NowNs() + 400'000'000ull;
    }
    if (start_profile_ && phase_ == Phase::kClosed) {
      start_profile_ = false;
      ps4_profile_set_enabled(1);
      const bool started = ps4_profile_start(kProfileSeconds, "quick menu");
      REXLOG_INFO("[menu] CPU profile of {:.0f} s {}", kProfileSeconds, started ? "started" : "not started");
    }

    const bool visible = phase_ == Phase::kOpening || phase_ == Phase::kOpen || phase_ == Phase::kClosing;
    if (visible) {
      DrawMenu(io, dt);
    } else if (phase_ == Phase::kReleasing) {
      HoldFocus();
    }
    DrawCounter(io, visible);
    DrawToast(io, dt);
    DrawPopup(io, dt);
    imgui_drawer()->SetContinuousRepaint(phase_ != Phase::kClosed || toast_left_ > 0.0f || PopupActive());
    if (Idle()) ReleaseLater();
  }

 private:
  enum class Phase { kClosed, kOpening, kOpen, kClosing, kReleasing };

  void Close() {
    if (phase_ != Phase::kOpen && phase_ != Phase::kOpening) return;
    phase_ = Phase::kClosing;
    rex::cvar::SaveConfig(g_state.config);
    if (dirty_) toast_left_ = 2.2f;
    REXLOG_INFO("[menu] closed, settings saved to {}", g_state.config.string());
  }

  std::vector<Row> BuildRows(int tab) {
    std::vector<Row> rows;
    switch (tab) {
      case 0: {

        Row resolution;
        resolution.kind = Row::Kind::kChoice;
        resolution.label = "Game resolution";
        resolution.options = {"960 x 540", "1280 x 720", "1600 x 900", "1920 x 1080"};
        resolution.get = [] { return REXCVAR_GET(rb2_video_mode); };
        resolution.set = [](int v) { SetCvar("rb2_video_mode", std::to_string(v)); };
        resolution.restart = true;
        resolution.help = "Video mode reported to the game at launch. Fixed-size passes can keep their own resolution. "
                          "The PS4 display and this menu stay at 1080p.";
        rows.push_back(std::move(resolution));

        Row scaling;
        scaling.kind = Row::Kind::kChoice;
        scaling.label = "Upscaling";
        scaling.options = {"Bilinear", "AMD FSR 1"};
        scaling.get = [] { return rex::cvar::GetFlagByName("present_effect") == "fsr" ? 1 : 0; };
        scaling.set = [](int v) {
          SetCvar("present_effect", v ? "fsr" : "bilinear");
          ApplyScaling();
        };
        scaling.help = "FSR 1 upscales smaller frames with EASU and sharpens with RCAS. "
                       "At native output size the presenter uses contrast-adaptive sharpening.";
        rows.push_back(std::move(scaling));

        Row sharp;
        sharp.kind = Row::Kind::kChoice;
        sharp.label = "FSR 1 sharpness";
        sharp.options = {"Soft", "Balanced", "Sharp", "Maximum"};
        sharp.get = [] {
          const double stops = rex::cvar::Query<double>("present_fsr_sharpness_reduction");
          return stops >= 1.5 ? 0 : stops >= 0.6 ? 1 : stops > 0.0 ? 2 : 3;
        };
        sharp.set = [](int v) {
          static constexpr const char* stops[] = {"2.0", "1.0", "0.2", "0.0"};
          SetCvar("present_fsr_sharpness_reduction", stops[v]);
          ApplyScaling();
        };
        sharp.help = "Adjusts the final RCAS pass when FSR 1 is upscaling the picture.";
        rows.push_back(std::move(sharp));

        Row players;
        players.kind = Row::Kind::kChoice;
        players.label = "Local players";
        players.options = {"1  (shared input)", "2  (Versus)"};
        players.get = [] { return REXCVAR_GET(rb2_players) - 1; };
        players.set = [](int v) { SetCvar("rb2_players", v ? "2" : "1"); };
        players.restart = true;
        players.help = "For two players sign each controller into a different PS4 user, restart and select Versus.";
        rows.push_back(std::move(players));

        Row aa;
        aa.kind = Row::Kind::kChoice;
        aa.label = "Anti-aliasing";
        aa.options = {"Off", "FXAA"};
        aa.get = [] { return rex::cvar::GetFlagByName("swap_post_effect") == "fxaa" ? 1 : 0; };
        aa.set = [](int v) {
          SetCvar("swap_post_effect", v ? "fxaa" : "none");
          rex_gpu_set_swap_post_effect(v);
        };
        aa.help = "Smooths jagged edges before the display scaling pass.";
        rows.push_back(std::move(aa));

        Row vsync;
        vsync.kind = Row::Kind::kSwitch;
        vsync.label = "VSync";
        vsync.get = [] { return REXCVAR_GET(rb2_vsync) ? 1 : 0; };
        vsync.set = [](int v) {
          SetCvar("rb2_vsync", v ? "true" : "false");
          ps4kit::set_force_vsync(v != 0);
        };
        vsync.help = "Wait for vertical blank before displaying each frame to avoid tearing.";
        rows.push_back(std::move(vsync));

        // v00.02: the SDK's vulkan_pipeline_skip_pending (vulkan/pipeline_cache.cpp), read at start.
        Row shaders;
        shaders.kind = Row::Kind::kChoice;
        shaders.label = "New shaders";
        shaders.options = {"Draw when ready  (smooth)", "Wait for them  (hitches)"};
        shaders.get = [] { return rex::cvar::Query<bool>("vulkan_pipeline_skip_pending") ? 0 : 1; };
        shaders.set = [](int v) { SetCvar("vulkan_pipeline_skip_pending", v ? "false" : "true"); };
        shaders.restart = true;
        shaders.help =
            "The first time an effect or material shows up, the PS4 has to build its GPU program (about 20 ms "
            "each). Draw when ready builds them in the background and leaves that object out for the few frames "
            "it takes; Wait for them holds the whole picture until they are built (v00.01's freezes). Programs "
            "built once are kept, so places already visited are smooth from the start.";
        rows.push_back(std::move(shaders));

        // v00.07: the SDK's vblank_at_gpu_wait (graphics_system.cpp), live.
        Row pacing;
        pacing.kind = Row::Kind::kChoice;
        pacing.label = "Frame pacing";
        pacing.options = {"Flip when ready  (fast)", "Wait for the 60 Hz tick"};
        pacing.get = [] { return rex::cvar::Query<bool>("vblank_at_gpu_wait") ? 0 : 1; };
        pacing.set = [](int v) { SetCvar("vblank_at_gpu_wait", v ? "false" : "true"); };
        pacing.help =
            "After each frame the game waits for the console's next screen refresh before it starts the next one. "
            "Flip when ready lets that refresh happen as soon as the frame is done (still 60 a second at most, so "
            "the game keeps its speed); below 60 fps that is worth a few frames a second.";
        rows.push_back(std::move(pacing));

        // v00.08: the SDK's gpu_rt_update_skip (vulkan/render_target_cache.cpp) and gpu_shader_load_cache
        // (command_processor.cpp), both live - off = v00.07's path, to tell whether a picture problem comes from them.
        Row shortcuts;
        shortcuts.kind = Row::Kind::kChoice;
        shortcuts.label = "GPU shortcuts";
        shortcuts.options = {"On  (faster)", "Off"};
        shortcuts.get = [] {
          return rex::cvar::Query<bool>("gpu_rt_update_skip") && rex::cvar::Query<bool>("gpu_shader_load_cache") ? 0
                                                                                                                : 1;
        };
        shortcuts.set = [](int v) {
          SetCvar("gpu_rt_update_skip", v ? "false" : "true");
          SetCvar("gpu_shader_load_cache", v ? "false" : "true");
        };
        shortcuts.help =
            "Skips work the GPU emulation repeats for every draw: setting up the same render targets again and "
            "looking up the same shaders again. If something looks wrong on screen, switch this off to see "
            "whether it comes from them.";
        rows.push_back(std::move(shortcuts));

        // v00.07: the SDK's vulkan_repeat_draw_shortcut (vulkan/command_processor.cpp), live.
        Row repeat;
        repeat.kind = Row::Kind::kChoice;
        repeat.label = "Repeat-draw shortcut";
        repeat.options = {"On  (faster)", "Off  (full work)"};
        repeat.get = [] { return rex::cvar::Query<bool>("vulkan_repeat_draw_shortcut") ? 0 : 1; };
        repeat.set = [](int v) { SetCvar("vulkan_repeat_draw_shortcut", v ? "false" : "true"); };
        repeat.help =
            "Most draws in busy views only change their shader constants from the draw before. For those the GPU "
            "emulation reuses that draw's shader variants, pipeline, viewport, samplers and texture sets instead of "
            "working them out again. If something looks wrong on screen, switch this off to compare.";
        rows.push_back(std::move(repeat));
        break;
      }
      case 1: {
        Row counter;
        counter.kind = Row::Kind::kChoice;
        counter.label = "Frame counter";
        counter.options = {"Off", "FPS", "Detailed"};
        counter.get = [] { return int(REXCVAR_GET(rb2_frame_counter)); };
        counter.set = [](int v) { SetCvar("rb2_frame_counter", std::to_string(v)); };
        counter.help =
            "The game's frames a second, counted at its swaps. Detailed adds the average and worst frame time of "
            "the last second, and a graph of the last 120 frames (the drops show as spikes).";
        rows.push_back(std::move(counter));

        Row corner;
        corner.kind = Row::Kind::kChoice;
        corner.label = "Position";
        corner.options = {"Top left", "Top right"};
        corner.get = [] { return int(REXCVAR_GET(rb2_frame_counter_corner)); };
        corner.set = [](int v) { SetCvar("rb2_frame_counter_corner", std::to_string(v)); };
        corner.help = "Where the frame counter sits on the screen.";
        rows.push_back(std::move(corner));
        break;
      }
      case 2: {
        Row profile;
        profile.kind = Row::Kind::kAction;
        profile.label = "Record a CPU profile";
        profile.run = [this] {
          start_profile_ = true;
          Close();
        };
        profile.help = fmt::format(
            "Closes the menu, then samples every thread for {:.0f} s of play and writes the result to {}/profiles: "
            "what to send when a scene is slow.",
            kProfileSeconds, ps4_diag_data_dir());
        rows.push_back(std::move(profile));

        Row autop;
        autop.kind = Row::Kind::kSwitch;
        autop.label = "Profile slow gameplay";
        autop.get = [] { return REXCVAR_GET(rb2_auto_profile) ? 1 : 0; };
        autop.set = [](int v) { SetCvar("rb2_auto_profile", v ? "true" : "false"); };
        autop.help = fmt::format(
            "Once a session, the first time the game stays under {} FPS for {} s, records an {:.0f} s CPU profile "
            "to {}/profiles on its own.",
            REXCVAR_GET(rb2_auto_profile_fps), REXCVAR_GET(rb2_auto_profile_s), kProfileSeconds,
            ps4_diag_data_dir());
        rows.push_back(std::move(autop));
        Row waits;
        waits.kind = Row::Kind::kSwitch;
        waits.label = "Long-wait log";
        waits.get = [] { return rex::cvar::Query<bool>("kernel_wait_report") ? 1 : 0; };
        waits.set = [](int v) { SetCvar("kernel_wait_report", v ? "true" : "false"); };
        waits.help = fmt::format(
            "Every {} s, writes the game threads that have waited 2 s or more to the log in {}/logs: what to send "
            "when the game stops.",
            rex::cvar::Query<int32_t>("kernel_wait_report_s"), ps4_diag_data_dir());
        rows.push_back(std::move(waits));

        Row logs;
        logs.label = "Logs";
        logs.info = fmt::format("{}/logs", ps4_diag_data_dir());
        rows.push_back(std::move(logs));
        break;
      }
      case kAchievementsTab: {  // the game's achievements (achievements.cpp)
        const auto list = rb2::achievements::List();
        uint32_t got = 0, score = 0, total = 0;
        for (const auto& e : list) {
          total += e.gamerscore;
          if (e.unlocked) {
            ++got;
            score += e.gamerscore;
          }
        }
        Row summary;
        summary.label = "Unlocked";
        summary.info = list.empty() ? "the game's list is not loaded yet"
                                    : fmt::format("{} of {}  ·  {} of {} G", got, list.size(), score, total);
        rows.push_back(std::move(summary));
        Row popups;
        popups.kind = Row::Kind::kSwitch;
        popups.label = "Unlock pop-ups";
        popups.get = [] { return rex::cvar::Query<bool>("rb2_achievement_popups") ? 1 : 0; };
        popups.set = [](int v) { SetCvar("rb2_achievement_popups", v ? "true" : "false"); };
        popups.help =
            "A pop-up at the top of the screen when you earn an achievement. Your achievements are kept on the "
            "console, in the game's data folder.";
        rows.push_back(std::move(popups));
        Row test;
        test.kind = Row::Kind::kAction;
        test.label = "Test pop-up";
        test.run = [this] { PushAchievement("Achievement test", 50); };
        test.help = "Shows what an unlock looks like (nothing is unlocked).";
        rows.push_back(std::move(test));
        for (const auto& e : list) {
          Row row;
          row.kind = Row::Kind::kEntry;
          const bool hidden = e.secret && !e.unlocked;
          row.label = hidden ? "Secret achievement" : e.name;
          row.trophy = TierColour(e.gamerscore);
          row.earned = e.unlocked;
          row.info = e.unlocked ? rb2::achievements::DateText(e.filetime) : fmt::format("{} G", e.gamerscore);
          if (hidden) {
            row.help = "Keep playing to reveal it.";
          } else {
            const std::string& d = e.unlocked || e.locked_description.empty() ? e.description : e.locked_description;
            row.help = fmt::format("{}  ({} G){}", d, e.gamerscore, e.unlocked ? "  ·  unlocked" : "");
          }
          rows.push_back(std::move(row));
        }
        break;
      }
      default: {
        auto info = [&rows](const char* label, std::string value) {
          Row row;
          row.label = label;
          row.info = std::move(value);
          rows.push_back(std::move(row));
        };
        info("Build", fmt::format("v{}  ·  {}", RB2_VERSION, RB2_COMMIT));
        info("Game", "Dragon Ball Raging Blast 2 (2010)");
        info("Executable", "4E4D0826, PAL 339D827F, 0.0.0.3");
        const unsigned mhz = ps4_kit_cpu_mhz();
        info("CPU", fmt::format("PowerPC recompiled to x86-64, cores at {:.2f} GHz", mhz / 1000.0));
        info("Console", ConsoleText());
        info("GPU", "Xenos emulation on Vulkan (RADV)");
        info("Menu", "L3 + R3 opens and closes it");
        break;
      }
    }
    return rows;
  }

  static bool Selectable(const Row& row) { return row.kind != Row::Kind::kInfo; }  // kEntry is

  void MoveSelection(const std::vector<Row>& rows, int step) {
    if (rows.empty()) return;
    const int n = int(rows.size());
    for (int k = 1; k <= n; ++k) {
      const int i = ((selected_ + step * k) % n + n) % n;
      if (Selectable(rows[size_t(i)])) {
        selected_ = i;
        return;
      }
    }
  }

  void HandleInput(std::vector<Row>& rows) {
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) {
      tab_ = (tab_ + (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) ? 1 : kTabCount - 1)) % kTabCount;
      selected_ = -1;
      first_ = 0;
      jump_ = true;
      rows = BuildRows(tab_);
    }
    if (selected_ < 0 || selected_ >= int(rows.size()) || !Selectable(rows[size_t(selected_)])) {
      selected_ = -1;
      MoveSelection(rows, 1);
    }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
      Close();
      return;
    }
    if (selected_ < 0) return;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, true)) MoveSelection(rows, 1);
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, true)) MoveSelection(rows, -1);
    Row& row = rows[size_t(selected_)];
    const bool left = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft, true);
    const bool right = ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight, true);
    const bool cross = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
    switch (row.kind) {
      case Row::Kind::kChoice: {
        const int n = int(row.options.size());
        const int step = left ? -1 : (right || cross) ? 1 : 0;
        if (step && n) {
          row.set(((row.get() + step) % n + n) % n);
          nudge_ = float(step);
          dirty_ = true;
        }
        break;
      }
      case Row::Kind::kSwitch:
        if (cross || left || right) {
          const int v = left ? 0 : right ? 1 : !row.get();
          if (v != row.get()) {
            row.set(v);
            dirty_ = true;
          }
        }
        break;
      case Row::Kind::kAction:
        if (cross && row.run) row.run();
        break;
      case Row::Kind::kInfo:
      case Row::Kind::kEntry:
        break;
    }
  }

  void DrawMenu(ImGuiIO& io, float dt) {
    std::vector<Row> rows = BuildRows(tab_);
    if (phase_ == Phase::kOpen || phase_ == Phase::kOpening) HandleInput(rows);

    // A full-screen window that holds the navigation focus (the game's pad stays neutral) and is drawn into.
    ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(io.DisplaySize, ImGuiCond_Always);
    ImGui::Begin("##rb2-quick-menu", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float u = io.DisplaySize.y / 720.0f;
    const float t = EaseOut(open_);
    const float W = std::min(io.DisplaySize.x * 0.46f, 520.0f * u);
    const float x0 = -W * (1.0f - t);
    const float H = io.DisplaySize.y;
    const float pad = 46.0f * u;

    // The game behind: dimmed, darker towards the panel.
    draw->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, int(110 * t)));
    draw->AddRectFilledMultiColor(ImVec2(x0 + W, 0), ImVec2(x0 + W + 260.0f * u, H), IM_COL32(0, 0, 0, int(150 * t)),
                                  IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, int(150 * t)));
    // The panel and its edge.
    draw->AddRectFilled(ImVec2(x0, 0), ImVec2(x0 + W, H), WithAlpha(kPanel, std::max(t, 0.6f)));
    draw->AddRectFilledMultiColor(ImVec2(x0, 0), ImVec2(x0 + W, 220.0f * u), AccentAlpha(30), AccentAlpha(0),
                                  AccentAlpha(0), AccentAlpha(0));
    draw->AddRectFilled(ImVec2(x0 + W - 2.0f * u, 0), ImVec2(x0 + W, H), kAccent);

    // Title.
    float y = 44.0f * u;
    Text(draw, g_fonts.title, ImVec2(x0 + pad, y), kText, "RAGING BLAST 2");
    y += g_fonts.title->LegacySize * u + 6.0f * u;
    draw->AddRectFilled(ImVec2(x0 + pad, y), ImVec2(x0 + pad + 54.0f * u, y + 3.0f * u), kAccent);
    const std::string subtitle = fmt::format("PS4  ·  QUICK MENU  ·  v{}", RB2_VERSION);
    Text(draw, g_fonts.small, ImVec2(x0 + pad + 66.0f * u, y - 6.0f * u), kDim, subtitle.c_str());
    y += 34.0f * u;

    // Tabs.
    const float cap_h = 20.0f * u;
    float tx = x0 + pad;
    tx += DrawKeyCap(draw, "L1", ImVec2(tx, y), cap_h, 1.0f) + 14.0f * u;
    for (int i = 0; i < kTabCount; ++i) {
      const ImVec2 size = TextSize(g_fonts.tab, kTabs[i]);
      const float ty = y + (cap_h - size.y) * 0.5f;
      Text(draw, g_fonts.tab, ImVec2(tx, ty), i == tab_ ? kText : kFaint, kTabs[i]);
      if (i == tab_) {
        draw->AddRectFilled(ImVec2(tx, ty + size.y + 5.0f * u), ImVec2(tx + size.x, ty + size.y + 7.5f * u), kAccent);
      }
      tx += size.x + 20.0f * u;
    }
    DrawKeyCap(draw, "R1", ImVec2(tx - 6.0f * u, y), cap_h, 1.0f);
    y += cap_h + 26.0f * u;
    draw->AddLine(ImVec2(x0 + pad, y), ImVec2(x0 + W - pad, y), kLine, 1.0f);
    y += 10.0f * u;

    // Rows: as many as fit above the description and the hints; the list scrolls with the selection.
    const float row_h = 54.0f * u;
    const float rows_top = y;
    const int visible = std::max(3, int((H - 44.0f * u - 16.0f * u - 120.0f * u - rows_top) / row_h));
    if (selected_ >= 0) {
      if (selected_ < first_) first_ = selected_;
      if (selected_ >= first_ + visible) first_ = selected_ - visible + 1;
    }
    first_ = std::clamp(first_, 0, std::max(0, int(rows.size()) - visible));
    if (selected_ >= 0) {
      const float target = rows_top + float(selected_ - first_) * row_h;
      highlight_y_ = highlight_y_ < 0.0f || jump_
                         ? target
                         : highlight_y_ + (target - highlight_y_) * std::min(1.0f, dt * 18.0f);
    }
    jump_ = false;
    if (selected_ >= 0) {
      const float hy = highlight_y_;
      draw->AddRectFilledMultiColor(ImVec2(x0, hy), ImVec2(x0 + W - 2.0f * u, hy + row_h), AccentAlpha(70),
                                    AccentAlpha(8), AccentAlpha(8), AccentAlpha(70));
      draw->AddRectFilled(ImVec2(x0, hy), ImVec2(x0 + 4.0f * u, hy + row_h), kAccent);
    }
    nudge_ *= std::max(0.0f, 1.0f - dt * 12.0f);
    for (size_t i = 0; i < rows.size(); ++i) {
      if (int(i) < first_ || int(i) >= first_ + visible) continue;
      const Row& row = rows[i];
      const bool sel = int(i) == selected_;
      const float ry = rows_top + float(int(i) - first_) * row_h;
      const float mid = ry + row_h * 0.5f;
      const ImVec2 lsize = TextSize(g_fonts.row, row.label.c_str());
      float lx = x0 + pad;
      if (row.kind == Row::Kind::kEntry && row.trophy) {
        DrawTrophy(draw, ImVec2(lx + 9.0f * u, mid), 9.0f * u, row.earned ? row.trophy : kFaint);
        lx += 28.0f * u;
      }
      const ImU32 lc = sel                                            ? kText
                       : row.kind == Row::Kind::kInfo                  ? kDim
                       : row.kind == Row::Kind::kEntry && !row.earned ? kDim
                                                                       : IM_COL32(204, 200, 196, 255);
      Text(draw, g_fonts.row, ImVec2(lx, mid - lsize.y * 0.5f), lc, row.label.c_str());
      if (i + 1 < rows.size() && int(i) + 1 < first_ + visible) {
        draw->AddLine(ImVec2(x0 + pad, ry + row_h), ImVec2(x0 + W - pad, ry + row_h), kLine, 1.0f);
      }
      const float right = x0 + W - pad;
      switch (row.kind) {
        case Row::Kind::kChoice: {
          const int v = std::clamp(row.get(), 0, int(row.options.size()) - 1);
          const char* value = row.options[size_t(v)].c_str();
          const ImVec2 vs = TextSize(g_fonts.value, value);
          const float arrow = 5.0f * u;
          const float shift = sel ? nudge_ * 4.0f * u : 0.0f;
          const float vx = right - arrow * 2.0f - 12.0f * u - vs.x + shift;
          Text(draw, g_fonts.value, ImVec2(vx, mid - vs.y * 0.5f), sel ? kText : kDim, value);
          if (sel) {
            const ImU32 c = kAccent;
            const float lx = vx - 12.0f * u - shift;
            draw->AddTriangleFilled(ImVec2(lx - arrow, mid), ImVec2(lx + arrow * 0.4f, mid - arrow),
                                    ImVec2(lx + arrow * 0.4f, mid + arrow), c);
            const float rx = right - arrow;
            draw->AddTriangleFilled(ImVec2(rx + arrow, mid), ImVec2(rx - arrow * 0.4f, mid + arrow),
                                    ImVec2(rx - arrow * 0.4f, mid - arrow), c);
          }
          // The position among the options: small marks under the value.
          const float dots_w = float(row.options.size()) * 9.0f * u;
          float dx = right - arrow * 2.0f - 12.0f * u - dots_w + 3.0f * u;
          for (size_t k = 0; k < row.options.size(); ++k, dx += 9.0f * u) {
            draw->AddRectFilled(ImVec2(dx, mid + vs.y * 0.5f + 4.0f * u),
                                ImVec2(dx + 6.0f * u, mid + vs.y * 0.5f + 6.0f * u),
                                int(k) == v ? (sel ? kAccent : kDim) : kFaint);
          }
          break;
        }
        case Row::Kind::kSwitch: {
          const bool on = row.get() != 0;
          const float sw = 46.0f * u, sh = 24.0f * u;
          const ImVec2 a(right - sw, mid - sh * 0.5f), b(right, mid + sh * 0.5f);
          draw->AddRectFilled(a, b, on ? kAccent : IM_COL32(60, 58, 56, 255), sh * 0.5f);
          const float kx = on ? b.x - sh * 0.5f : a.x + sh * 0.5f;
          draw->AddCircleFilled(ImVec2(kx, mid), sh * 0.5f - 3.0f * u, on ? kText : IM_COL32(172, 170, 168, 255), 24);
          const char* state = on ? "ON" : "OFF";
          const ImVec2 ss = TextSize(g_fonts.small, state);
          Text(draw, g_fonts.small, ImVec2(a.x - 10.0f * u - ss.x, mid - ss.y * 0.5f), sel ? kText : kDim, state);
          break;
        }
        case Row::Kind::kAction: {
          const char* label = "START";
          const ImVec2 ls = TextSize(g_fonts.small, label);
          const float bw = ls.x + 40.0f * u, bh = 26.0f * u;
          const ImVec2 a(right - bw, mid - bh * 0.5f), b(right, mid + bh * 0.5f);
          if (sel) draw->AddRectFilled(a, b, kAccent, 3.0f * u);
          draw->AddRect(a, b, sel ? kAccent : kFaint, 3.0f * u, 0, 1.3f);
          DrawMark(draw, Mark::kCross, ImVec2(a.x + 13.0f * u, mid), 6.5f * u, 1.0f);
          Text(draw, g_fonts.small, ImVec2(a.x + 25.0f * u, mid - ls.y * 0.5f), kText, label);
          break;
        }
        case Row::Kind::kInfo:
        case Row::Kind::kEntry: {
          const ImVec2 is = TextSize(g_fonts.body, row.info.c_str());
          const ImU32 vc = row.kind == Row::Kind::kEntry ? (row.earned ? kGood : kDim) : kText;
          Text(draw, g_fonts.body, ImVec2(right - is.x, mid - is.y * 0.5f), vc, row.info.c_str());
          break;
        }
      }
    }
    if (int(rows.size()) > visible) {  // where the list is
      const std::string where =
          fmt::format("{}-{} of {}", first_ + 1, std::min(int(rows.size()), first_ + visible), rows.size());
      const ImVec2 ws = TextSize(g_fonts.small, where.c_str());
      Text(draw, g_fonts.small, ImVec2(x0 + W - pad - ws.x, rows_top - ws.y - 4.0f * u), kFaint, where.c_str());
    }
    y = rows_top + float(std::min(int(rows.size()), visible)) * row_h + 26.0f * u;

    // The selected row's description.
    if (selected_ >= 0 && selected_ < int(rows.size())) {
      const Row& row = rows[size_t(selected_)];
      if (row.restart) {
        const char* tag = "NEXT START";
        const ImVec2 ts = TextSize(g_fonts.small, tag);
        draw->AddRectFilled(ImVec2(x0 + pad, y), ImVec2(x0 + pad + ts.x + 14.0f * u, y + ts.y + 6.0f * u), kAmber,
                            3.0f * u);
        Text(draw, g_fonts.small, ImVec2(x0 + pad + 7.0f * u, y + 3.0f * u), IM_COL32(20, 16, 8, 255), tag);
        Text(draw, g_fonts.small, ImVec2(x0 + pad + ts.x + 24.0f * u, y + 3.0f * u), kAmber,
             "applies when the game is started again");
        y += ts.y + 16.0f * u;
      }
      Text(draw, g_fonts.body, ImVec2(x0 + pad, y), kDim, row.help.c_str(), W - pad * 2.0f);
    } else if (tab_ == kAboutTab) {
      Text(draw, g_fonts.body, ImVec2(x0 + pad, y), kDim,
           "Dragon Ball Raging Blast 2 for PS4. Built with WistfulHopes' RB2 project, ReXGlue and ps4-kit. "
           "Quick menu adapted from the Gears of War 2 PS4 port.",
           W - pad * 2.0f);
    }

    // The buttons' hints.
    const float fy = H - 44.0f * u;
    draw->AddLine(ImVec2(x0 + pad, fy - 16.0f * u), ImVec2(x0 + W - pad, fy - 16.0f * u), kLine, 1.0f);
    float hx = x0 + pad;
    const float r = 8.0f * u;
    auto hint = [&](Mark mark, const char* label) {
      hx += DrawMark(draw, mark, ImVec2(hx + r, fy + r), r, 1.0f) + 7.0f * u;
      const ImVec2 s = TextSize(g_fonts.body, label);
      Text(draw, g_fonts.body, ImVec2(hx, fy + r - s.y * 0.5f), kDim, label);
      hx += s.x + 22.0f * u;
    };
    if (selected_ >= 0) {
      hint(Mark::kDpadVertical, "Move");
      const Row::Kind kind = rows[size_t(selected_)].kind;
      if (kind == Row::Kind::kChoice) hint(Mark::kDpadHorizontal, "Change");
      if (kind == Row::Kind::kSwitch) hint(Mark::kCross, "Switch");
      if (kind == Row::Kind::kAction) hint(Mark::kCross, "Start");
    }
    hint(Mark::kCircle, "Close");
    const char* combo = "L3 + R3";
    const ImVec2 cs = TextSize(g_fonts.small, combo);
    Text(draw, g_fonts.small, ImVec2(x0 + W - pad - cs.x, fy + r - cs.y * 0.5f), kFaint, combo);

    ImGui::End();
  }

  void DrawCounter(ImGuiIO& io, bool menu_visible) {
    const int32_t mode = REXCVAR_GET(rb2_frame_counter);
    const bool profiling = ps4_profile_running() != 0;
    if (mode <= 0 && !profiling) return;
    const bool right_corner = REXCVAR_GET(rb2_frame_counter_corner) == 1;
    if (menu_visible && !right_corner) return;  // under the panel
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const float u = io.DisplaySize.y / 720.0f;
    const FrameStats stats = ReadStats(120);
    const float margin = 18.0f * u, padx = 12.0f * u, pady = 8.0f * u;

    char fps_text[16];
    std::snprintf(fps_text, sizeof(fps_text), "%.0f", stats.fps);
    const ImVec2 fs = TextSize(g_fonts.counter, fps_text);
    const ImVec2 ls = TextSize(g_fonts.small, "FPS");
    float w = fs.x + ls.x + padx * 2.0f + 6.0f * u + 14.0f * u;
    float h = fs.y + pady * 2.0f;
    std::string detail;
    const float graph_h = 40.0f * u;
    if (mode >= 2) {
      detail = fmt::format("{:.1f} ms  ·  worst {:.1f} ms", stats.frame_ms, stats.worst_ms);
      w = std::max(w, TextSize(g_fonts.small, detail.c_str()).x + padx * 2.0f);
      w = std::max(w, 200.0f * u);
      h += TextSize(g_fonts.small, detail.c_str()).y + 6.0f * u + graph_h + 8.0f * u;
    }
    if (profiling) h += 20.0f * u;
    const float x = right_corner ? io.DisplaySize.x - margin - w : margin;
    const float y = margin;
    draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(8, 8, 10, 190), 6.0f * u);
    draw->AddRectFilled(ImVec2(x, y + 6.0f * u), ImVec2(x + 3.0f * u, y + h - 6.0f * u), FpsColour(stats.fps));

    float cy = y + pady;
    draw->AddCircleFilled(ImVec2(x + padx + 4.0f * u, cy + fs.y * 0.5f), 4.0f * u, FpsColour(stats.fps), 16);
    Text(draw, g_fonts.counter, ImVec2(x + padx + 14.0f * u, cy), kText, fps_text);
    Text(draw, g_fonts.small, ImVec2(x + padx + 14.0f * u + fs.x + 6.0f * u, cy + fs.y - ls.y - 3.0f * u), kDim, "FPS");
    cy += fs.y + 4.0f * u;
    if (mode >= 2) {
      Text(draw, g_fonts.small, ImVec2(x + padx, cy), kDim, detail.c_str());
      cy += TextSize(g_fonts.small, detail.c_str()).y + 6.0f * u;
      // The last frames' times, 0..50 ms, with the 60 and 30 fps lines.
      const ImVec2 g0(x + padx, cy), g1(x + w - padx, cy + graph_h);
      draw->AddRectFilled(g0, g1, IM_COL32(255, 255, 255, 10), 2.0f * u);
      auto line_at = [&](float ms) { return g1.y - (g1.y - g0.y) * std::min(ms, 50.0f) / 50.0f; };
      draw->AddLine(ImVec2(g0.x, line_at(16.7f)), ImVec2(g1.x, line_at(16.7f)), WithAlpha(kGood, 0.35f), 1.0f);
      draw->AddLine(ImVec2(g0.x, line_at(33.3f)), ImVec2(g1.x, line_at(33.3f)), WithAlpha(kFair, 0.35f), 1.0f);
      if (stats.history.size() >= 2) {
        std::vector<ImVec2> points;
        points.reserve(stats.history.size());
        const float step = (g1.x - g0.x) / float(120 - 1);
        float px = g1.x - step * float(stats.history.size() - 1);
        for (const float ms : stats.history) {
          points.emplace_back(px, line_at(ms));
          px += step;
        }
        draw->AddPolyline(points.data(), int(points.size()), kText, ImDrawFlags_None, 1.4f * u);
      }
      cy += graph_h + 8.0f * u;
    }
    if (profiling) {
      Text(draw, g_fonts.small, ImVec2(x + padx, cy), kAmber, "Recording a CPU profile");
    }
  }

  void DrawToast(ImGuiIO& io, float dt) {
    if (toast_left_ <= 0.0f) return;
    toast_left_ -= dt;
    const float alpha = std::clamp(toast_left_ / 0.4f, 0.0f, 1.0f);
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const float u = io.DisplaySize.y / 720.0f;
    const char* text = "Settings saved";
    const ImVec2 s = TextSize(g_fonts.body, text);
    const float w = s.x + 40.0f * u, h = s.y + 18.0f * u;
    const ImVec2 a(io.DisplaySize.x - 28.0f * u - w, io.DisplaySize.y - 32.0f * u - h);
    draw->AddRectFilled(a, ImVec2(a.x + w, a.y + h), WithAlpha(IM_COL32(16, 14, 12, 235), alpha), 5.0f * u);
    draw->AddRectFilled(a, ImVec2(a.x + 3.0f * u, a.y + h), WithAlpha(kAccent, alpha));
    draw->AddCircleFilled(ImVec2(a.x + 16.0f * u, a.y + h * 0.5f), 3.5f * u, WithAlpha(kGood, alpha), 12);
    Text(draw, g_fonts.body, ImVec2(a.x + 28.0f * u, a.y + (h - s.y) * 0.5f), WithAlpha(kText, alpha), text);
  }

  // The achievement pop-up: slides down at the top centre, 5 s, then the next one.
  bool PopupActive() const { return !popups_.empty(); }
  void DrawPopup(ImGuiIO& io, float dt) {
    if (popups_.empty()) return;
    constexpr float kShow = 5.0f;
    popup_t_ += dt;
    if (popup_t_ >= kShow) {
      popups_.pop_front();
      popup_t_ = 0.0f;
      return;
    }
    const auto& p = popups_.front();
    const float in = std::clamp(popup_t_ / 0.35f, 0.0f, 1.0f), out = std::clamp((kShow - popup_t_) / 0.4f, 0.0f, 1.0f);
    const float alpha = std::min(in, out);
    const float u = io.DisplaySize.y / 720.0f;
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const char* head = "ACHIEVEMENT UNLOCKED";
    const std::string score = fmt::format("{} G", p.gamerscore);
    const ImVec2 hs = TextSize(g_fonts.small, head), ns = TextSize(g_fonts.row, p.name.c_str()),
                 ss = TextSize(g_fonts.small, score.c_str());
    const float icon = 44.0f * u, padx = 16.0f * u;
    const float w = std::max(320.0f * u, icon + padx * 3.0f + std::max(hs.x + ss.x + 16.0f * u, ns.x));
    const float h = 66.0f * u;
    const float x = (io.DisplaySize.x - w) * 0.5f;
    const float y = 26.0f * u - (1.0f - EaseOut(in)) * (h + 30.0f * u);
    draw->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), WithAlpha(IM_COL32(16, 13, 11, 238), alpha), 8.0f * u);
    draw->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), WithAlpha(IM_COL32(255, 255, 255, 28), alpha), 8.0f * u, 0, 1.0f);
    const ImU32 tier = TierColour(p.gamerscore);
    const ImVec2 ic(x + padx + icon * 0.5f, y + h * 0.5f);
    draw->AddCircleFilled(ic, icon * 0.5f, WithAlpha(IM_COL32(255, 255, 255, 14), alpha), 32);
    draw->AddCircle(ic, icon * 0.5f, WithAlpha(tier, alpha * 0.8f), 32, 1.5f * u);
    DrawTrophy(draw, ic, icon * 0.27f, WithAlpha(tier, alpha));
    const float tx = x + padx * 2.0f + icon;
    Text(draw, g_fonts.small, ImVec2(tx, y + 12.0f * u), WithAlpha(tier, alpha), head);
    Text(draw, g_fonts.small, ImVec2(x + w - padx - ss.x, y + 12.0f * u), WithAlpha(kDim, alpha), score.c_str());
    Text(draw, g_fonts.row, ImVec2(tx, y + h - 14.0f * u - ns.y), WithAlpha(kText, alpha), p.name.c_str());
  }

  struct Popup {
    std::string name;
    uint32_t gamerscore = 0;
  };
  std::deque<Popup> popups_;
  float popup_t_ = 0.0f;

  // While the buttons that closed the menu are held: an empty window keeps the navigation focus (so the game's pad
  // stays neutral) until they are released.
  void HoldFocus() {
    ImGui::SetNextWindowPos(ImVec2(-100.0f, -100.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(1.0f, 1.0f), ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##rb2-menu-release", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
    ImGui::End();
  }

  Phase phase_ = Phase::kClosed;
  float open_ = 0.0f;
  int tab_ = 0;
  int selected_ = -1;
  int first_ = 0;  // the first row drawn (the list scrolls)
  float highlight_y_ = -1.0f;
  bool jump_ = true;
  float nudge_ = 0.0f;
  bool combo_held_ = false;
  bool dirty_ = false;
  bool start_profile_ = false;
  float toast_left_ = 0.0f;
};

// UI thread: the dialog for the menu (made when it is first needed).
QuickMenu& Dialog() {
  if (!g_state.dialog) g_state.dialog = new QuickMenu(g_state.drawer);
  return *g_state.dialog;
}

void Open(int tab) {
  if (!g_state.drawer) return;
  Dialog().Show(tab);
  g_state.drawer->SetContinuousRepaint(true);
  g_state.drawer->RequestRepaint();
}

// The dialog cannot delete itself inside its own Draw: after it, on the UI thread.
void ReleaseLater() {
  static bool pending = false;
  if (pending || !g_state.context) return;
  pending = true;
  g_state.context->CallInUIThreadDeferred([] {
    pending = false;
    if (g_state.dialog && g_state.dialog->Idle()) {
      delete g_state.dialog;
      g_state.dialog = nullptr;
    }
  });
}

// The drawer schedules its own repaints while the panel is active.
}  // namespace

void Configure() {
  constexpr int widths[] = {960, 1280, 1600, 1920};
  constexpr int heights[] = {540, 720, 900, 1080};
  // Start from a known display mode after upgrading. Closing the menu persists
  // the migration flag together with any new choices.
  if (!REXCVAR_GET(rb2_video_v5)) {
    SetCvar("present_effect", "bilinear");
    SetCvar("rb2_video_mode", "1");
    SetCvar("rb2_video_v5", "true");
  }
  const int mode = std::clamp(int(REXCVAR_GET(rb2_video_mode)), 0, 3);
  REXLOG_INFO("[RB2] PAL v00.05 guest mode {}x{}", widths[mode], heights[mode]);
  SetCvar("video_mode_width", std::to_string(widths[mode]));
  SetCvar("video_mode_height", std::to_string(heights[mode]));
  SetCvar("video_mode_alta_definicion", "true");
  SetCvar("local_users", std::to_string(REXCVAR_GET(rb2_players)));
  ps4kit::set_force_vsync(REXCVAR_GET(rb2_vsync));
}

void SetPresenter(rex::ui::Presenter* presenter) {
  g_presenter = presenter;
  ApplyScaling();
}

void Detach() {
  delete g_state.dialog;
  g_state = {};
  g_presenter = nullptr;
}

void ShowAchievement(const std::string& name, uint32_t gamerscore) {
  if (!g_state.context) return;
  g_state.context->CallInUIThreadDeferred([name, gamerscore] {
    if (!g_state.drawer) return;
    Dialog().PushAchievement(name, gamerscore);
    g_state.drawer->SetContinuousRepaint(true);
    g_state.drawer->RequestRepaint();
  });
}

void ShowAchievementsList() {
  REXLOG_INFO("[menu] the game asked for its achievements list (XamShowAchievementsUI)");
  if (g_state.context && g_state.drawer) g_state.context->CallInUIThread([] { Open(kAchievementsTab); });
}

std::string ConsoleText() {
  const unsigned mhz = ps4_kit_cpu_mhz();
  if (sceKernelHasNeoMode() == 1) {
    return mhz >= 2000 ? "PS4 Pro, Boost Mode on"
                       : "PS4 Pro, Boost Mode off: Settings > System > Boost Mode gives 2.13 GHz";
  }
  return "PS4";
}

void AddFonts(ImFontAtlas* atlas) {
  static const ImWchar kLatin[] = {0x0020, 0x00FF, 0x2013, 0x2014, 0x2022, 0x2022, 0x2026, 0x2026, 0};
  static const ImWchar kCapitals[] = {0x0020, 0x005A, 0};
  g_fonts.title = AddLato(atlas, kLatoBlack, sizeof(kLatoBlack), 40.0f, kCapitals);
  g_fonts.tab = AddLato(atlas, kLatoBlack, sizeof(kLatoBlack), 15.0f, kLatin);
  g_fonts.row = AddLato(atlas, kLatoRegular, sizeof(kLatoRegular), 18.0f, kLatin);
  g_fonts.value = AddLato(atlas, kLatoBlack, sizeof(kLatoBlack), 16.0f, kLatin);
  g_fonts.body = AddLato(atlas, kLatoRegular, sizeof(kLatoRegular), 14.0f, kLatin);
  g_fonts.counter = AddLato(atlas, kLatoBlack, sizeof(kLatoBlack), 26.0f, kLatin);
  g_fonts.small = AddLato(atlas, kLatoRegular, sizeof(kLatoRegular), 12.0f, kLatin);
  if (!g_fonts.title || !g_fonts.tab || !g_fonts.row || !g_fonts.value || !g_fonts.body || !g_fonts.counter ||
      !g_fonts.small) {
    REXLOG_ERROR("[menu] the Lato fonts could not be loaded");
  }
}

void Attach(rex::ui::WindowedAppContext& context, rex::ui::ImGuiDrawer* drawer, std::filesystem::path config) {
  g_state.context = &context;
  g_state.drawer = drawer;
  g_state.config = std::move(config);
  if (!g_fonts.row) {
    REXLOG_WARN("[menu] no fonts: the quick menu is off");
    g_state.drawer = nullptr;
    return;
  }
  drawer->SetContinuousRepaint(false);

  if (REXCVAR_GET(rb2_frame_counter) > 0) Dialog();
  REXLOG_INFO("[menu] L3+R3 opens the quick menu (settings saved to {})", g_state.config.string());
}

std::string StatsText() {
  const FrameStats stats = ReadStats(0);
  return fmt::format("{:.1f} fps, {:.1f} ms a frame (worst {:.1f} ms in the last second), {} swaps so far", stats.fps,
                     stats.frame_ms, stats.worst_ms, g_swaps.load(std::memory_order_acquire));
}

// v00.07: the SDK's GPU census (vulkan/command_processor.cpp): every draw's render targets and textures and every
// resolve counted by kind for a few frames - which passes a slow frame's draws belong to.
extern "C" void rex_gpu_census_start(uint32_t frames);
// v00.05: the draws of the last frame the command processor swapped (vulkan/command_processor.cpp).
extern "C" uint32_t rex_gpu_last_frame_draws(void);
extern "C" size_t rex_gpu_census_text(char* out, size_t size);

namespace {
// v00.09: started together with the automatic profile, in the slow view itself (v00.07-v00.08 waited for the profile
// to end, and the view had often changed by then; the census costs ~3 frames of the 8 s profile): 3 frames, written
// to <data>/profiles/census_<n>.txt.
enum class CensusState { kIdle, kRunning, kDone };
CensusState g_census_state = CensusState::kIdle;

void StartCensus() {
  if (g_census_state != CensusState::kIdle) return;
  rex_gpu_census_start(3);
  g_census_state = CensusState::kRunning;
  REXLOG_INFO("[menu] GPU census of 3 frames started (with the automatic profile)");
}

void PollCensus() {
  static uint32_t polls = 0;
  CensusState& state = g_census_state;
  if (state != CensusState::kRunning) return;
  const size_t size = rex_gpu_census_text(nullptr, 0);
  if (!size) {
    if (++polls > 600) {  // 600 swaps without a result: give up
      state = CensusState::kDone;
      REXLOG_WARN("[menu] GPU census gave nothing");
    }
    return;
  }
  state = CensusState::kDone;
  std::string text(size + 1, '\0');
  text.resize(rex_gpu_census_text(text.data(), text.size()));
  std::error_code ec;
  const std::filesystem::path dir = g_state.config.parent_path() / "profiles";
  std::filesystem::create_directories(dir, ec);
  std::filesystem::path out;
  for (int i = 1; i < 100; ++i) {
    out = dir / fmt::format("census_{}.txt", i);
    if (!std::filesystem::exists(out, ec)) break;
  }
  if (FILE* f = std::fopen(out.c_str(), "wb")) {
    std::fwrite(text.data(), 1, text.size(), f);
    std::fclose(f);
    REXLOG_INFO("[menu] GPU census written to {} ({} bytes)", out.string(), text.size());
  } else {
    REXLOG_WARN("[menu] GPU census: {} not writable", out.string());
  }
}
}  // namespace

void NoteSwap() {
  const uint32_t n = g_swaps.load(std::memory_order_relaxed);
  const uint64_t now = NowNs();
  g_swap_ns[n % kRing].store(now, std::memory_order_relaxed);
  g_swaps.store(n + 1, std::memory_order_release);  // one writer: the game's swapping thread
  // rb2_auto_profile: seconds in a row under rb2_auto_profile_fps swaps, checked once a second. v00.05: only
  // seconds whose frames average rb2_auto_profile_draws draws or more count - v00.04's profile went to the intro's
  // logos (30 fps movies, 2 draws a frame).
  static uint64_t second_start = 0, slow_since = 0;
  static uint32_t second_swaps = 0;
  static uint64_t second_draws = 0;
  static bool profiled = false;
  ++second_swaps;
  second_draws += rex_gpu_last_frame_draws();
  if (!second_start) second_start = now;
  if (now - second_start >= 1'000'000'000ull) {
    const bool slow = second_swaps < uint32_t(REXCVAR_GET(rb2_auto_profile_fps)) &&
                      second_draws >= uint64_t(second_swaps) * uint32_t(REXCVAR_GET(rb2_auto_profile_draws));
    second_swaps = 0;
    second_draws = 0;
    second_start = now;
    if (!slow) {
      slow_since = 0;
    } else if (!slow_since) {
      slow_since = now;
    } else if (!profiled && REXCVAR_GET(rb2_auto_profile) &&
               now - slow_since >= uint64_t(REXCVAR_GET(rb2_auto_profile_s)) * 1'000'000'000ull &&
               ps4_profile_running() == 0) {
      profiled = true;
      ps4_profile_set_enabled(1);
      static char label[64];
      snprintf(label, sizeof(label), "auto: under %d fps for %d s", REXCVAR_GET(rb2_auto_profile_fps),
               REXCVAR_GET(rb2_auto_profile_s));
      const bool started = ps4_profile_start(kProfileSeconds, label);
      REXLOG_INFO("[menu] {}: CPU profile of {:.0f} s {}", label + 6, kProfileSeconds,
                  started ? "started (rb2_auto_profile)" : "not started");
      StartCensus();
    }
  }
  PollCensus();
  if (rex::input::ps4::PS4InputDriver::TakeMenuCombo()) {
    if (g_menu_owns_combo.load() || NowNs() < g_combo_quiet_until_ns.load()) return;
    if (g_state.context && g_state.drawer) g_state.context->CallInUIThread([] { Open(); });
  }
}

}  // namespace rb2::menu

#include "quick_menu.h"
#include "frame_blend.h"

#include <imgui.h>
#include <rex/cvar.h>
#include <rex/input/ps4/ps4_input_driver.h>
#include <rex/ui/presenter.h>

REXCVAR_DEFINE_INT32(rb2_players, 2, "RB2", "Independent local controller slots").range(1, 2);
REXCVAR_DEFINE_BOOL(rb2_frame_blend, false, "RB2", "Experimental interpolated display frames");
REXCVAR_DEFINE_BOOL(rb2_fps, false, "RB2", "Show guest frames per second");

namespace rb2 {
namespace {
std::atomic<uint64_t> guest_frames{0};

void save(const char* name, const char* value) {
    if (rex::cvar::SetFlagByName(name, value))
        rex::cvar::SaveConfig("/data/RB2/rb2.toml");
}
}

void configure_runtime() {
    rex::cvar::SetFlagByName("local_users", std::to_string(REXCVAR_GET(rb2_players)));
    video::frame_generation = REXCVAR_GET(rb2_frame_blend);
}

void count_guest_frame() { ++guest_frames; }

QuickMenu::QuickMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Presenter* presenter)
    : ImGuiDialog(drawer), presenter_(presenter) {
    drawer->SetContinuousRepaint(false);
}

void QuickMenu::OnDraw(ImGuiIO& io) {
    const bool driver_combo = rex::input::ps4::PS4InputDriver::TakeMenuCombo();
    const bool combo = ImGui::IsKeyDown(ImGuiKey_GamepadL3) && ImGui::IsKeyDown(ImGuiKey_GamepadR3);
    // Use the driver's edge when closed. Once the menu owns the pad, use
    // the UI reading; gameplay polling may be suspended while it has focus.
    if (!visible_ && (driver_combo || (combo && !combo_held_))) {
        visible_ = true;
        ImGui::SetNextWindowFocus();
    } else if (visible_ && ((combo && !combo_held_) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
        visible_ = false;
    }
    combo_held_ = combo || driver_combo;
    video::menu_open = visible_;
    imgui_drawer()->SetContinuousRepaint(visible_);

    auto now = std::chrono::steady_clock::now();
    const float seconds = std::chrono::duration<float>(now - sample_time_).count();
    if (seconds >= 1.0f) {
        const auto frames = guest_frames.load();
        guest_fps_ = float(frames - last_frames_) / seconds;
        last_frames_ = frames;
        sample_time_ = now;
    }
    if (visible_) {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(520, 0));
        ImGui::Begin("Raging Blast 2 | Quick menu", nullptr,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
        bool players = REXCVAR_GET(rb2_players) == 2;
        if (ImGui::Checkbox("Two local players (restart required)", &players))
            save("rb2_players", players ? "2" : "1");
        bool fsr = rex::cvar::GetFlagByName("present_effect") == "fsr";
        if (ImGui::Checkbox("FSR 1 spatial upscaling", &fsr)) {
            save("present_effect", fsr ? "fsr" : "bilinear");
            if (auto* presenter = presenter_) {
                auto paint = presenter->GetGuestOutputPaintConfigFromUIThread();
                using Effect = rex::ui::Presenter::GuestOutputPaintConfig::Effect;
                paint.SetEffect(fsr ? Effect::kFsr : Effect::kBilinear);
                presenter->SetGuestOutputPaintConfigFromUIThread(paint);
            }
        }
        bool generation = REXCVAR_GET(rb2_frame_blend);
        if (ImGui::Checkbox("Frame generation (experimental blend)", &generation)) {
            save("rb2_frame_blend", generation ? "true" : "false");
            video::frame_generation = generation;
        }
        bool fps = REXCVAR_GET(rb2_fps);
        if (ImGui::Checkbox("Show guest FPS", &fps)) save("rb2_fps", fps ? "true" : "false");
        ImGui::Separator();
        ImGui::Text("%.1f guest FPS   |   %llu generated frames", guest_fps_,
                    static_cast<unsigned long long>(video::generated_frames.load()));
        ImGui::TextUnformatted("D-pad: navigate    Cross: change    Circle: close");
        ImGui::End();
    } else if (REXCVAR_GET(rb2_fps)) {
        ImGui::SetNextWindowPos(ImVec2(12, 12));
        ImGui::Begin("RB2 performance", nullptr, ImGuiWindowFlags_NoDecoration |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoFocusOnAppearing);
        ImGui::Text("%.1f guest FPS", guest_fps_);
        ImGui::End();
    }
}
}

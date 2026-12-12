#pragma once

#include <rex/ui/imgui_dialog.h>
#include <rex/ui/presenter.h>

#include <chrono>
#include <cstdint>

namespace rb2 {
void configure_runtime();
void count_guest_frame();

class QuickMenu final : public rex::ui::ImGuiDialog {
public:
    QuickMenu(rex::ui::ImGuiDrawer* drawer, rex::ui::Presenter* presenter);
private:
    void OnDraw(ImGuiIO& io) override;
    rex::ui::Presenter* presenter_;
    std::chrono::steady_clock::time_point sample_time_ = std::chrono::steady_clock::now();
    uint64_t last_frames_ = 0;
    float guest_fps_ = 0;
    bool visible_ = false;
    bool combo_held_ = false;
};
}

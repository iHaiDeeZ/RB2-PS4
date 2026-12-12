#include "rb2_init.h"
#include "quick_menu.h"
#include <rex/graphics/graphics_system.h>
#include <rex/kernel/xboxkrnl/video.h>
#include <ps4_kit.h>
#include <ps4_kit_diag.h>
#include <rex/cvar.h>
#include <rex/rex_app.h>

PS4_DIAG_DATA_DIR("/data/RB2");

extern "C" void ps4_kit_configure_heap(ps4_kit_heap_options* options) {
    options->log_tag = "rb2";
    options->source_order = PS4_KIT_HEAP_DIRECT_FIRST;
}

class RagingBlastApp : public rex::ReXApp {
public:
    using rex::ReXApp::ReXApp;
    static std::unique_ptr<rex::ui::WindowedApp> Create(rex::ui::WindowedAppContext& context) {
        return std::unique_ptr<RagingBlastApp>(new RagingBlastApp(context, "rb2", PPCImageConfig));
    }
private:
    bool bundled_game_ = false;
    std::unique_ptr<rb2::QuickMenu> quick_menu_;
protected:
    void OnPostSetup() override {
        if (imgui_drawer() && runtime()->graphics_system())
            quick_menu_ = std::make_unique<rb2::QuickMenu>(imgui_drawer(), runtime()->graphics_system()->presenter());
    }
    void OnPreLaunchModule() override {
        rex::kernel::xboxkrnl::SetGuestSwapHook(&rb2::count_guest_frame);
    }
    void OnShutdown() override {
        rex::kernel::xboxkrnl::SetGuestSwapHook(nullptr);
        quick_menu_.reset();
    }
    void OnPreSetup(rex::RuntimeConfig& config) override {
        rb2::configure_runtime();
        config.gpu_plugin = "xenos";
        rex::cvar::SetFlagByName("content_marketplace_root", bundled_game_ ? "/app0/content" : "/data/RB2/content");
    }
    void OnConfigurePaths(rex::PathConfig& paths) override {
        std::error_code error;
        bundled_game_ = std::filesystem::is_regular_file("/app0/game/default.xex", error);
        paths.game_data_root = bundled_game_ ? "/app0/game" : "/data/RB2";
    }
};
REX_DEFINE_APP(rb2, RagingBlastApp::Create)

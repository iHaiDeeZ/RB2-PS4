#include "rb2_init.h"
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
protected:
    void OnPreSetup(rex::RuntimeConfig& config) override {
        config.gpu_plugin = "xenos";
        rex::cvar::SetFlagByName("content_marketplace_root", "/data/RB2/content");
    }
    void OnConfigurePaths(rex::PathConfig& paths) override {
        paths.game_data_root = "/data/RB2";
    }
};
REX_DEFINE_APP(rb2, RagingBlastApp::Create)

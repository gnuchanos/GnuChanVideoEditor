#include "common/log.h"
#include "ui/ui_app.h"
#include "ui/ui_project.h"
#include "gnuchan_lang.h"

int main(void) {
    gnuchan_lang_init();
    gce_project_install_crash_handlers();
    gce_ui_app_t app;
    if (gce_ui_app_init(&app) != GCE_OK) {
        gce_log(GCE_LOG_ERROR, "ui", "init failed");
        return 1;
    }
    int rc = gce_ui_app_run(&app);
    gce_ui_app_shutdown(&app);
    return rc;
}

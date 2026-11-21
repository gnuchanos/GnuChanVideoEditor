#include "common/log.h"
#include "ui/ui_app.h"

int main(void) {
    gce_ui_app_t app;
    if (gce_ui_app_init(&app) != GCE_OK) {
        gce_log(GCE_LOG_ERROR, "ui", "init failed");
        return 1;
    }
    int rc = gce_ui_app_run(&app);
    gce_ui_app_shutdown(&app);
    return rc;
}

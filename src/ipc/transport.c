#include "ipc/transport.h"

#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "common/log.h"

gce_status_t gce_ipc_server_listen(const char *path, int *out_fd) {
    (void)path;
    (void)out_fd;
    gce_log(GCE_LOG_WARN, "ipc", "server_listen not implemented yet");
    return GCE_ERR_UNSUPPORTED;
}

gce_status_t gce_ipc_client_connect(const char *path, int *out_fd) {
    (void)path;
    (void)out_fd;
    gce_log(GCE_LOG_WARN, "ipc", "client_connect not implemented yet");
    return GCE_ERR_UNSUPPORTED;
}

gce_status_t gce_ipc_send(int fd, const gce_msg_header_t *hdr, const void *payload) {
    (void)fd;
    (void)hdr;
    (void)payload;
    return GCE_ERR_UNSUPPORTED;
}

gce_status_t gce_ipc_recv_header(int fd, gce_msg_header_t *out_hdr) {
    (void)fd;
    (void)out_hdr;
    return GCE_ERR_UNSUPPORTED;
}

void gce_ipc_close(int *fd) {
    if (fd && *fd >= 0) {
        close(*fd);
        *fd = -1;
    }
}

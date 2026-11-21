#ifndef GCE_IPC_TRANSPORT_H
#define GCE_IPC_TRANSPORT_H

#include <stddef.h>
#include "ipc/protocol.h"
#include "common/types.h"

gce_status_t gce_ipc_server_listen(const char *path, int *out_fd);
gce_status_t gce_ipc_client_connect(const char *path, int *out_fd);
gce_status_t gce_ipc_send(int fd, const gce_msg_header_t *hdr, const void *payload);
gce_status_t gce_ipc_recv_header(int fd, gce_msg_header_t *out_hdr);
void gce_ipc_close(int *fd);

#endif /* GCE_IPC_TRANSPORT_H */

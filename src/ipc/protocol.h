#ifndef GCE_IPC_PROTOCOL_H
#define GCE_IPC_PROTOCOL_H

#include <stdint.h>

#define GCE_IPC_SOCKET_PATH "/tmp/gce-backend.sock"
#define GCE_IPC_PROTOCOL_VERSION 1

typedef enum {
    GCE_MSG_HELLO = 1,
    GCE_MSG_HELLO_ACK,
    GCE_MSG_OPEN_MEDIA,
    GCE_MSG_PLAY,
    GCE_MSG_PAUSE,
    GCE_MSG_SEEK,
    GCE_MSG_SHUTDOWN,
    GCE_MSG_STATUS,
    GCE_MSG_ERROR
} gce_msg_type_t;

typedef struct {
    uint32_t magic;   /* 'GCE1' */
    uint32_t version;
    uint32_t type;    /* gce_msg_type_t */
    uint32_t size;    /* payload bytes following header */
} gce_msg_header_t;

typedef struct {
    int64_t pts_us;
} gce_seek_payload_t;

#endif /* GCE_IPC_PROTOCOL_H */

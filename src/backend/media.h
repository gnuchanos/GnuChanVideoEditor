#ifndef GCE_BACKEND_MEDIA_H
#define GCE_BACKEND_MEDIA_H

#include "common/types.h"

/* Medya katmani: demux/decode/encode (FFmpeg + VA-API/NVDEC/NVENC hedefli) */

gce_status_t gce_media_init(void);
gce_status_t gce_media_open(const char *path);
void gce_media_shutdown(void);

#endif /* GCE_BACKEND_MEDIA_H */

#ifndef SCOPED_FS_CHECKPOINT_FORMAT_H
#define SCOPED_FS_CHECKPOINT_FORMAT_H
#include "scoped_native.h"
/* Internal to this native backend. Reopen and flush the same pinned directory on Windows. */
int sf_sync_checkpoint_dir(sf_dir dir);
#define SF_CHECKPOINT_COUNT 1024u
#define SF_CHECKPOINT_PAYLOAD 131072u
#define SF_CHECKPOINT_MEMORY 65536u
#define SF_CHECKPOINT_STRIDE (SF_CHECKPOINT_PAYLOAD + 12u)
#define SF_CHECKPOINT_DATA_BASE (2048u + 2u * (SF_CHECKPOINT_MEMORY + 8u))
#define SF_CHECKPOINT_FILE_MAX (SF_CHECKPOINT_DATA_BASE + SF_CHECKPOINT_COUNT * SF_CHECKPOINT_STRIDE)
#endif

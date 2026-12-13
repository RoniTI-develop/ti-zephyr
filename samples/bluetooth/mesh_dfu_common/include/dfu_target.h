/*
 * Copyright (c) 2025, Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef DFU_TARGET_H_
#define DFU_TARGET_H_

#include <stdbool.h>
#include <zephyr/bluetooth/mesh.h>

#ifdef __cplusplus
extern "C" {
#endif

extern struct bt_mesh_dfu_srv dfu_srv;

int dfu_target_init(struct bt_mesh_blob_io_flash *fs);
int dfu_target_confirm_image(void);

/**
 * @brief Hook called when a DFU transfer becomes active or inactive.
 *
 * Weak no-op by default. An application may override it, e.g. to poll the
 * Friend faster while an image is being received.
 *
 * @param active true when a transfer starts/recovers, false when it ends,
 *               fails, is cancelled or the image is about to be applied.
 */
void dfu_target_xfer_active(bool active);

#ifdef __cplusplus
}
#endif

#endif /* DFU_TARGET_H_ */
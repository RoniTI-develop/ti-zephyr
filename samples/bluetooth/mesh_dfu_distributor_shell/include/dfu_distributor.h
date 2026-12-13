/*
 * Copyright (c) 2024 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef DFU_DISTRIBUTOR_H
#define DFU_DISTRIBUTOR_H

#include <zephyr/bluetooth/mesh.h>

#ifdef __cplusplus
extern "C" {
#endif

extern struct bt_mesh_dfd_srv dfd_srv;

int dfu_distributor_init();

#ifdef __cplusplus
}
#endif

#endif /* DFU_DISTRIBUTOR_H */

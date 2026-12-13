/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef SMP_GATT_CLIENT_H
#define SMP_GATT_CLIENT_H

#include <zephyr/shell/shell.h>

/* `dfup smp-scan [seconds]`: list nearby devices (index, address, RSSI, name). */
int smp_gatt_cmd_scan(const struct shell *sh, size_t argc, char **argv);
/* `dfup prov-scan [seconds]`: list unprovisioned PB-GATT devices with their UUID. */
int smp_gatt_cmd_prov_scan(const struct shell *sh, size_t argc, char **argv);
/* `dfup prov-gatt <index> <addr> [force]`: provision a device from prov-scan over PB-GATT. */
int smp_gatt_cmd_prov_gatt(const struct shell *sh, size_t argc, char **argv);
/* `dfup smp-connect <index>`: connect to a scanned device and find its SMP service. */
int smp_gatt_cmd_connect(const struct shell *sh, size_t argc, char **argv);
/* `dfup smp-upload [image_num]`: push the image stored in slot1 to the connected device. */
int smp_gatt_cmd_upload(const struct shell *sh, size_t argc, char **argv);
/* `dfup smp-list`: show the connected device's images. */
int smp_gatt_cmd_list(const struct shell *sh, size_t argc, char **argv);
/* `dfup smp-disconnect` */
int smp_gatt_cmd_disconnect(const struct shell *sh, size_t argc, char **argv);

/* `dfup erase [all]`: erase the image uploaded into this board's own slot1. */
int smp_gatt_cmd_erase_local(const struct shell *sh, size_t argc, char **argv);
/* `dfup smp-erase`: erase slot 1 on the connected device over SMP (always the whole slot). */
int smp_gatt_cmd_erase_remote(const struct shell *sh, size_t argc, char **argv);

#endif /* SMP_GATT_CLIENT_H */

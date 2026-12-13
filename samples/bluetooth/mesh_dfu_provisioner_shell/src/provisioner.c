/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <string.h>
#include <zephyr/sys/util.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/mesh.h>

#include "smp_gatt_client.h"
#include "net_watch.h"

#define NET_IDX 0
#define APP_IDX 0
#define SELF_ADDR 1

/*
 * `dfup net-init`: create the CDB, one app key and provision the local node, so that
 * `mesh prov beacon-listen on` / `mesh prov remote-adv` can then add nodes.
 * Mirrors samples/bluetooth/mesh_provisioner/src/main.c.
 */
/* Parse a 32 hex character key. Returns 0 on success. */
static int parse_key(const char *hex, uint8_t key[16])
{
	if (strlen(hex) != 32 || hex2bin(hex, 32, key, 16) != 16) {
		return -EINVAL;
	}

	return 0;
}

static int cmd_net_init(const struct shell *sh, size_t argc, char *argv[])
{
	struct bt_mesh_cdb_app_key *key;
	uint8_t net_key[16], app_key[16], dev_key[16];
	uint8_t status = 0;
	int err;

	if (bt_mesh_is_provisioned()) {
		shell_print(sh, "Already provisioned. Use `mesh reset` to start over.");
		return 0;
	}

	/* Optional fixed keys, so a sniffer (Ellisys) can be given the same keys every run */
	if (argc > 1) {
		if (parse_key(argv[1], net_key)) {
			shell_error(sh, "NetKey must be 32 hex characters");
			return -EINVAL;
		}
	} else {
		bt_rand(net_key, sizeof(net_key));
	}

	if (argc > 2) {
		if (parse_key(argv[2], app_key)) {
			shell_error(sh, "AppKey must be 32 hex characters");
			return -EINVAL;
		}
	} else {
		bt_rand(app_key, sizeof(app_key));
	}

	err = bt_mesh_cdb_create(net_key);
	if (err) {
		shell_error(sh, "CDB create failed (%d)", err);
		return err;
	}

	key = bt_mesh_cdb_app_key_alloc(NET_IDX, APP_IDX);
	if (!key) {
		shell_error(sh, "App key alloc failed");
		return -ENOMEM;
	}

	err = bt_mesh_cdb_app_key_import(key, 0, app_key);
	if (err) {
		shell_error(sh, "App key import failed (%d)", err);
		return err;
	}

	if (IS_ENABLED(CONFIG_BT_SETTINGS)) {
		bt_mesh_cdb_app_key_store(key);
	}

	bt_rand(dev_key, sizeof(dev_key));
	err = bt_mesh_provision(net_key, NET_IDX, 0, 0, SELF_ADDR, dev_key);
	if (err) {
		shell_error(sh, "Local provisioning failed (%d)", err);
		return err;
	}

	err = bt_mesh_cfg_cli_app_key_add(NET_IDX, SELF_ADDR, NET_IDX, APP_IDX, app_key, &status);
	if (err || status) {
		shell_error(sh, "Local app key add failed (err %d, status %u)", err, status);
		return err ? err : -EIO;
	}

	shell_print(sh, "Network created: addr 0x%04x, NetKey %u, AppKey %u",
		    SELF_ADDR, NET_IDX, APP_IDX);
	shell_print(sh, "Add nodes: dfup prov-scan / mesh prov remote-gatt <uuid> 0 <addr> 0");
	return 0;
}


#if defined(CONFIG_APP_GATT_ONLY)
int cmd_gatt_only(const struct shell *sh, size_t argc, char **argv);
#define GATT_ONLY_CMD \
	SHELL_CMD_ARG(gatt-only, NULL, "[on|off] phone-like: proxy only", cmd_gatt_only, 1, 1),
#else
#define GATT_ONLY_CMD
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(dfup_cmds,
	SHELL_CMD_ARG(net-init, NULL,
		      "[netkey] [appkey]  Create the network. Keys are 32 hex chars, random if omitted",
		      cmd_net_init, 1, 2),
	SHELL_CMD_ARG(prov-scan, NULL, "[seconds]  List unprovisioned PB-GATT devices (name, UUID)",
		      smp_gatt_cmd_prov_scan, 1, 1),
	SHELL_CMD_ARG(prov-gatt, NULL,
		      "<index> <addr> [force]  Provision a device from prov-scan. Refuses an "
		      "address that is active on the network but not in the CDB, unless force",
		      smp_gatt_cmd_prov_gatt, 3, 1),
	SHELL_CMD_ARG(smp-scan, NULL, "[seconds] [name|proxy]  List nearby devices; [name] keeps only names containing it, proxy only Mesh Proxy devices",
		      smp_gatt_cmd_scan, 1, 2),
	SHELL_CMD_ARG(smp-connect, NULL, "<index>  Connect to a device from smp-scan",
		      smp_gatt_cmd_connect, 2, 0),
	SHELL_CMD_ARG(smp-list, NULL, "Show images on the connected device",
		      smp_gatt_cmd_list, 1, 0),
	SHELL_CMD_ARG(smp-upload, NULL,
		      "[image_num]  Upload the image in slot1 to the connected device (SMP)",
		      smp_gatt_cmd_upload, 1, 1),
	SHELL_CMD_ARG(smp-erase, NULL,
		      "Erase slot 1 on the connected device over SMP (whole slot)",
		      smp_gatt_cmd_erase_remote, 1, 0),
	SHELL_CMD_ARG(erase, NULL,
		      "[all]  Erase the image uploaded into this board's slot1",
		      smp_gatt_cmd_erase_local, 1, 1),
	SHELL_CMD_ARG(smp-disconnect, NULL, "Disconnect from the device",
		      smp_gatt_cmd_disconnect, 1, 0),
	GATT_ONLY_CMD
	NET_WATCH_CMD
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(dfup, &dfup_cmds, "DFU provisioner helpers", NULL);

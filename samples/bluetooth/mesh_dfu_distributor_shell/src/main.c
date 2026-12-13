/* main.c - Application main entry point */

/*
 * Copyright (c) 2017 Intel Corporation
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <zephyr/sys/printk.h>

#include <zephyr/settings/settings.h>
#include <zephyr/devicetree.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/sys/byteorder.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/mesh.h>

#include <zephyr/logging/log.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/mesh/shell.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_uart.h>
#include <stdlib.h>

#include "board.h"
#include "dfu_distributor.h"

static struct bt_mesh_blob_io_flash blob_io_fs;

static void attention_on(const struct bt_mesh_model *mod)
{
	board_led_set(true);
}

static void attention_off(const struct bt_mesh_model *mod)
{
	board_led_set(false);
}

static const struct bt_mesh_health_srv_cb health_cb = {
	.attn_on = attention_on,
	.attn_off = attention_off,
};

static struct bt_mesh_health_srv health_srv = {
	.cb = &health_cb,
};

BT_MESH_HEALTH_PUB_DEFINE(health_pub, 0);


static struct bt_mesh_cfg_cli cfg_cli = {
};

/* This application only needs one element to contain its models */
static const struct bt_mesh_model models[] = {
	BT_MESH_MODEL_CFG_SRV,
	BT_MESH_MODEL_CFG_CLI(&cfg_cli),
	BT_MESH_MODEL_HEALTH_SRV(&health_srv, &health_pub),
	BT_MESH_MODEL_DFD_SRV(&dfd_srv),
};

static const struct bt_mesh_elem elements[] = {
	BT_MESH_ELEM(0, models, BT_MESH_MODEL_NONE),
};

static const struct bt_mesh_comp comp = {
	.cid = BT_COMP_ID_LF,
	.elem = elements,
	.elem_count = ARRAY_SIZE(elements),
};

/* Provisioning */

/* Zephyr 4.x: the OOB output value is a little-endian byte array (up to 32 bytes) */
static int output_numeric(bt_mesh_output_action_t action, uint8_t *numeric, size_t size)
{
	uint32_t number = 0;

	/* BT_MESH_DISPLAY_NUMBER with output_size = 4 never needs more than 4 bytes */
	memcpy(&number, numeric, MIN(size, sizeof(number)));
	number = sys_le32_to_cpu(number);

	printk("OOB Number: %u\n", number);

	board_output_number(action, number);

	return 0;
}

static void prov_complete(uint16_t net_idx, uint16_t addr)
{
	board_prov_complete();
}

static void prov_reset(void)
{
	bt_mesh_prov_enable(BT_MESH_PROV_ADV | BT_MESH_PROV_GATT);
}

static uint8_t dev_uuid[16];

static const struct bt_mesh_prov prov = {
	.uuid = dev_uuid,
	.output_size = 4,
	.output_actions = BT_MESH_DISPLAY_NUMBER,
	.output_numeric = output_numeric,
	.complete = prov_complete,
	.reset = prov_reset,
};

/* The mesh shell async callbacks (dfu_img_cb, blob, rpr, ...) print with
 * bt_mesh_shell_ctx_shell, which is NULL until the `mesh init` shell command runs.
 * Without it "mesh models dfu cli target-imgs" crashes (usage fault) on the reply.
 * The shell thread may not be up in bt_ready(), so run it a little later.
 */
static void mesh_shell_init_work(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(mesh_shell_init, mesh_shell_init_work);

static void mesh_shell_init_work(struct k_work *work)
{
	static int tries;
	const struct shell *sh = shell_backend_uart_get_ptr();
	int err = shell_execute_cmd(sh, "mesh init");

	if (err && ++tries < 10) {
		k_work_schedule(&mesh_shell_init, K_MSEC(200));
	} else if (err) {
		printk("mesh init failed (%d), type it manually\n", err);
	} else {
		/* shell_execute_cmd() does not redraw the prompt (only the shell thread
		 * does). An empty print erases the line and prints the prompt again.
		 */
		shell_fprintf(sh, SHELL_NORMAL, "");
	}
}

static void bt_ready(int err)
{
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
		return;
	}

	printk("Bluetooth initialized\n");

	err = bt_mesh_init(&prov, &comp);
	if (err) {
		printk("Initializing mesh failed (err %d)\n", err);
		return;
	}

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	/* Same as typing `mesh init` (sets bt_mesh_shell_ctx_shell) */
	k_work_schedule(&mesh_shell_init, K_MSEC(500));

	/* This will be a no-op if settings_load() loaded provisioning info */
	bt_mesh_prov_enable(BT_MESH_PROV_ADV | BT_MESH_PROV_GATT);

	printk("Mesh initialized\n");
}

#define APP_BUILD_BANNER "BUILD: mesh_dfu_distributor_shell " __DATE__ " " __TIME__

/* The log backend is not up during early boot, so a print in main() can be lost.
 * Type "build" in the shell to see which image is running.
 */
static int cmd_build(const struct shell *sh, size_t argc, char **argv)
{
	shell_print(sh, "%s", APP_BUILD_BANNER);
	return 0;
}

SHELL_CMD_REGISTER(build, NULL, "Print the app build date and time", cmd_build);

int main(void)
{
	int err = -1;

	/* LOG_MODE_IMMEDIATE drops printk() until the shell log backend is active, so
	 * give the shell thread time to start before the first prints.
	 */
	k_sleep(K_MSEC(200));

	printk(APP_BUILD_BANNER "\n");
	printk("Initializing...\n");

	if (IS_ENABLED(CONFIG_HWINFO)) {
		err = hwinfo_get_device_id(dev_uuid, sizeof(dev_uuid));
	}

	if (err < 0) {
		dev_uuid[0] = 0xdd;
		dev_uuid[1] = 0xdd;
	}

	err = board_init();
	if (err) {
		printk("Board init failed (err: %d)\n", err);
		return 0;
	}

	err = bt_mesh_blob_io_flash_init(&blob_io_fs, PARTITION_ID(slot1_partition),
					 0);
	if (err) {
		printk("Failed to initalize BLOB IO Flash Module: %d\n", err);
		return err;
	}

	err = dfu_distributor_init(&blob_io_fs);
	if (err) {
		printk("Failed to initialize DFU Distributor: %d\n", err);
		return err;
	}

	/* Initialize the Bluetooth Subsystem */
	/* Printed again here: the shell log backend is up by now */
	printk(APP_BUILD_BANNER "\n");
	err = bt_enable(bt_ready);
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
	}


#if DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_shell_uart), zephyr_cdc_acm_uart)
	const struct device *dev;
	uint32_t dtr = 0;

	dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_shell_uart));
	if (!device_is_ready(dev)) {
		return 0;
	}

	while (!dtr) {
		uart_line_ctrl_get(dev, UART_LINE_CTRL_DTR, &dtr);
		k_sleep(K_MSEC(100));
	}
#endif

	return 0;
}



static void test_scan_cb(const bt_addr_le_t *addr, int8_t rssi,uint8_t type, struct net_buf_simple *ad)
{
/* ignore reports */
}
// /* usage: tscan on <interval> <window> (units 0.625 ms) */
// 	tscan off
// 	/
static int cmd_tscan(const struct shell *sh, size_t argc, char **argv)
{
	int err;
	
	if (argc >= 2 && !strcmp(argv[1], "off")) {
	err = bt_le_scan_stop();
	shell_print(sh, "scan stop: %d", err);
	return 0;
	}
	struct bt_le_scan_param p = {
	.type = BT_LE_SCAN_TYPE_PASSIVE,
	.options = BT_LE_SCAN_OPT_NONE,
	.interval = (argc >= 3) ? strtoul(argv[2], NULL, 0) : 0x0060,
	.window = (argc >= 4) ? strtoul(argv[3], NULL, 0) : 0x0030,
	};
	err = bt_le_scan_start(&p, test_scan_cb);
	shell_print(sh, "scan start int=%u win=%u: %d", p.interval, p.window, err);
	return 0;
}

SHELL_CMD_REGISTER(tscan, NULL, "Test scan: tscan on [int] [win] | tscan off", cmd_tscan);

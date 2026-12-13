/*
 * Copyright (c) 2017 Intel Corporation
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/settings/settings.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/mesh.h>
#include <zephyr/bluetooth/mesh/shell.h>
#include <zephyr/shell/shell.h>
#if defined(CONFIG_SHELL_BACKEND_SERIAL)
#include <zephyr/shell/shell_uart.h>
#endif
#if defined(CONFIG_SHELL_BACKEND_RTT)
#include <zephyr/shell/shell_rtt.h>
#endif


#include "board.h"

/*
 * The provisioner plays the role the phone has today: it builds the mesh network
 * (provision + configure nodes, via the stock `mesh` shell commands and `dfup net-init`)
 * and uploads the signed image to the Distributor over SMP (`dfup smp-*`, smp_gatt_client.c).
 * The Distributor then distributes the image to the targets with its own shell commands.
 */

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

static struct bt_mesh_cfg_cli cfg_cli;

static const struct bt_mesh_model models[] = {
	BT_MESH_MODEL_CFG_SRV,
	BT_MESH_MODEL_CFG_CLI(&cfg_cli),
	BT_MESH_MODEL_HEALTH_SRV(&health_srv, &health_pub),
};

static const struct bt_mesh_elem elements[] = {
	BT_MESH_ELEM(0, models, BT_MESH_MODEL_NONE),
};

static const struct bt_mesh_comp comp = {
	.cid = BT_COMP_ID_LF,
	.elem = elements,
	.elem_count = ARRAY_SIZE(elements),
};

/* The shell thread may not be up when bt_ready() runs, so run `mesh init` a little later. */
static void mesh_shell_init_work(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(mesh_shell_init, mesh_shell_init_work);

static void mesh_shell_init_work(struct k_work *work)
{
	static int tries;
	
	const struct shell *sh =
#if defined(CONFIG_SHELL_BACKEND_RTT)
		shell_backend_rtt_get_ptr();
#elif defined(CONFIG_SHELL_BACKEND_SERIAL)
		shell_backend_uart_get_ptr();
#else
		NULL;
#endif

	if (sh == NULL) {
		return;
	}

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

	/* bt_mesh_shell_prov provides the stock `mesh prov ...` shell behaviour */
	err = bt_mesh_init(&bt_mesh_shell_prov, &comp);
	if (err) {
		printk("Initializing mesh failed (err %d)\n", err);
		return;
	}

	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	/* Same as typing `mesh init`: lets the mesh shell print provisioning events */
	k_work_schedule(&mesh_shell_init, K_MSEC(500));

	if (bt_mesh_is_provisioned()) {
		printk("Mesh network restored from flash\n");
	} else {
		printk("No network. Run: dfup net-init\n");
	}
}

int main(void)
{
	int err;

	/* Give the shell thread time to start before the first prints (as the Distributor does) */
	k_sleep(K_MSEC(200));

	printk("Mesh DFU provisioner\n");

	err = board_init();
	if (err) {
		printk("Board init failed (err %d)\n", err);
		return 0;
	}

	err = bt_enable(bt_ready);
	if (err) {
		printk("Bluetooth init failed (err %d)\n", err);
	}

	return 0;
}

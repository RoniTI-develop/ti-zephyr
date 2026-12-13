/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gap.h>

/* Mesh uses main + relay + GATT sets; this command needs one more. One link for SMP + PB-GATT. */
BUILD_ASSERT(CONFIG_BT_EXT_ADV_MAX_ADV_SET >= 4, "smp-adv needs a 4th adv set");
BUILD_ASSERT(CONFIG_BT_MAX_CONN >= 2, "smp-adv needs a connection for SMP");

#define SMP_ADV_NAME        "Zephyr BLE Mesh DFU Distributor"
#define SMP_ADV_DEFAULT_SEC 120U
#define SMP_ADV_MAX_SEC     3600U

static struct bt_le_ext_adv *smp_adv;
static struct k_work_delayable smp_adv_timeout;
static bool smp_adv_init_done;

/* Flags in AD; the complete name does not fit next to them, so it goes in the scan response */
static const struct bt_data smp_ad[] = {
	BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
};
static const struct bt_data smp_sd[] = {
	BT_DATA(BT_DATA_NAME_COMPLETE, SMP_ADV_NAME, sizeof(SMP_ADV_NAME) - 1),
};

static void smp_adv_free(const char *why)
{
	if (smp_adv == NULL) {
		return;
	}
	k_work_cancel_delayable(&smp_adv_timeout);
	(void)bt_le_ext_adv_stop(smp_adv);
	(void)bt_le_ext_adv_delete(smp_adv);
	smp_adv = NULL;
	printk("SMP adv OFF (%s)\n", why);
}

static void smp_adv_timeout_fn(struct k_work *work)
{
	smp_adv_free("timeout");
}

/* Per-set callback: only a connection to THIS set stops it (not a proxy connection) */
static void smp_adv_connected(struct bt_le_ext_adv *adv, struct bt_le_ext_adv_connected_info *info)
{
	if (adv == smp_adv) {
		smp_adv_free("connected");
	}
}

static const struct bt_le_ext_adv_cb smp_adv_cb = {
	.connected = smp_adv_connected,
};

static int smp_adv_on(const struct shell *sh, uint32_t seconds)
{
	/* Legacy connectable + scannable PDU (ADV_IND); name in the scan response */
	static const struct bt_le_adv_param param = BT_LE_ADV_PARAM_INIT(
		BT_LE_ADV_OPT_CONNECTABLE | BT_LE_ADV_OPT_SCANNABLE,
		BT_GAP_ADV_FAST_INT_MIN_2, BT_GAP_ADV_FAST_INT_MAX_2, NULL);
	int err;

	if (smp_adv != NULL) {
		/* Already on: restart the timeout */
		k_work_reschedule(&smp_adv_timeout, K_SECONDS(seconds));
		shell_print(sh, "SMP adv already ON, timeout restarted: %u s", seconds);
		return 0;
	}

	err = bt_le_ext_adv_create(&param, &smp_adv_cb, &smp_adv);
	if (err) {
		shell_error(sh, "bt_le_ext_adv_create failed (%d)%s", err,
			    err == -ENOMEM ? " - no free adv set" : "");
		smp_adv = NULL;
		return err;
	}

	err = bt_le_ext_adv_set_data(smp_adv, smp_ad, ARRAY_SIZE(smp_ad), smp_sd,
				     ARRAY_SIZE(smp_sd));
	if (err) {
		shell_error(sh, "bt_le_ext_adv_set_data failed (%d)", err);
		goto fail;
	}

	err = bt_le_ext_adv_start(smp_adv, BT_LE_EXT_ADV_START_DEFAULT);
	if (err) {
		shell_error(sh, "bt_le_ext_adv_start failed (%d)", err);
		goto fail;
	}

	k_work_reschedule(&smp_adv_timeout, K_SECONDS(seconds));
	shell_print(sh, "SMP adv ON for %u s (name \"%s\"). Stops on connection or timeout",
		    seconds, SMP_ADV_NAME);
	return 0;

fail:
	(void)bt_le_ext_adv_delete(smp_adv);
	smp_adv = NULL;
	return err;
}

int dfud_cmd_smp_adv(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t seconds = SMP_ADV_DEFAULT_SEC;
	int err = 0;

	if (!smp_adv_init_done) {
		k_work_init_delayable(&smp_adv_timeout, smp_adv_timeout_fn);
		smp_adv_init_done = true;
	}

	if (argc < 2) {
		shell_print(sh, "SMP adv is %s", smp_adv ? "ON" : "OFF");
		return 0;
	}

	if (strcmp(argv[1], "off") == 0) {
		if (smp_adv == NULL) {
			shell_print(sh, "SMP adv is already OFF");
		} else {
			smp_adv_free("stopped");
			shell_print(sh, "SMP adv OFF");
		}
		return 0;
	}

	if (strcmp(argv[1], "on") != 0) {
		shell_error(sh, "Usage: dfud smp-adv [on|off] [seconds]");
		return -EINVAL;
	}

	if (argc > 2) {
		seconds = shell_strtoul(argv[2], 0, &err);
		if (err || seconds == 0 || seconds > SMP_ADV_MAX_SEC) {
			shell_error(sh, "Seconds must be 1-%u", SMP_ADV_MAX_SEC);
			return -EINVAL;
		}
	}

	return smp_adv_on(sh, seconds);
}

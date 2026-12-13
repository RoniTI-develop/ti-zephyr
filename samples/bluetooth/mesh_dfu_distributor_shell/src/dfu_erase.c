/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/mesh.h>

#include "dfu_distributor.h"
#include "slot1_erase.h"

/* Declared only in the private subsys/bluetooth/mesh/dfu_slot.h; the symbol is not static. */
extern void bt_mesh_dfu_slot_del_all(void);

/*
 * `dfud erase [all]`: remove the firmware image uploaded into slot1 (over SMP) and forget the
 * mesh DFU slots that pointed at it. Without `all` only the image extent is erased.
 */
static int cmd_erase(const struct shell *sh, size_t argc, char **argv)
{
	bool whole = false;
	size_t erased;
	int err;

	if (argc > 1) {
		if (strcmp(argv[1], "all") != 0) {
			shell_error(sh, "Usage: dfud erase [all]");
			return -EINVAL;
		}
		whole = true;
	}

	/* The image is the source of a running distribution or the target of a running upload */
	if (dfd_srv.phase != BT_MESH_DFD_PHASE_IDLE &&
	    dfd_srv.phase != BT_MESH_DFD_PHASE_COMPLETED &&
	    dfd_srv.phase != BT_MESH_DFD_PHASE_FAILED) {
		shell_error(sh, "Distribution in progress (phase %d). Cancel it first", dfd_srv.phase);
		return -EBUSY;
	}

	if (dfd_srv.upload.phase == BT_MESH_DFD_UPLOAD_PHASE_TRANSFER_ACTIVE) {
		shell_error(sh, "A firmware upload is in progress. Try again when it ends");
		return -EBUSY;
	}

	/* Drop the mesh slot entries first so nothing refers to data we are about to erase */
	bt_mesh_dfu_slot_del_all();

	shell_print(sh, "Erasing %s of slot1 (this can take a while)...",
		    whole ? "the whole partition" : "the image");

	err = slot1_erase(whole, &erased);
	if (err == -EBADMSG || err == -EFBIG) {
		shell_error(sh, "Image in slot1 looks damaged (%d). Use: dfud erase all", err);
		return err;
	}
	if (err) {
		shell_error(sh, "Erase failed (%d)", err);
		return err;
	}

	if (erased == 0) {
		shell_print(sh, "No image in slot1, nothing erased. Mesh DFU slots cleared");
	} else {
		shell_print(sh, "Erased %zu bytes of slot1. Mesh DFU slots cleared", erased);
	}

	return 0;
}

/* In dfu_smp_adv.c */
int dfud_cmd_smp_adv(const struct shell *sh, size_t argc, char **argv);

SHELL_STATIC_SUBCMD_SET_CREATE(dfud_cmds,
	SHELL_CMD_ARG(erase, NULL,
		      "[all]  Erase the uploaded firmware image and clear the mesh DFU slots",
		      cmd_erase, 1, 1),
	SHELL_CMD_ARG(smp-adv, NULL,
		      "[on|off] [seconds]  Advertise connectable (default 120 s) so the provisioner "
		      "can find this node for an SMP upload; no argument prints the state",
		      dfud_cmd_smp_adv, 1, 2),
	SHELL_SUBCMD_SET_END
);

SHELL_CMD_REGISTER(dfud, &dfud_cmds, "DFU distributor helpers", NULL);

/*
 * GATT-only (phone-like) mode for mesh_dfu_provisioner_shell.
 * No Zephyr core file is changed: three mesh core functions are intercepted
 * with the linker option --wrap (see gatt_only.cmake).
 *
 * When on, the Provisioner:
 *  - sends nothing on the mesh advertising bearer (messages, relays, beacons);
 *  - ignores mesh network PDUs received over the air;
 *  - keeps scanning, so "mesh proxy connect" still finds proxy nodes;
 *  - warns "GATT-only: no proxy link" when a PDU cannot go out over GATT.
 * Not covered (static in adv.c): mesh beacons and PB-ADV received over the air
 * are still processed. Harmless for the test.
 */
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/mesh.h>

#include "adv.h"   /* subsys/bluetooth/mesh (private) */
#include "net.h"

static atomic_t gatt_only;

void gatt_only_set(bool enable)
{
	(void)atomic_set(&gatt_only, enable ? 1 : 0);
}

bool gatt_only_get(void)
{
	return atomic_get(&gatt_only) != 0;
}

/* ---- TX: nothing on the advertising bearer ---- */
void __real_bt_mesh_adv_send(struct bt_mesh_adv *adv, const struct bt_mesh_send_cb *cb,
			     void *cb_data);

void __wrap_bt_mesh_adv_send(struct bt_mesh_adv *adv, const struct bt_mesh_send_cb *cb,
			     void *cb_data)
{
	if (!gatt_only_get()) {
		__real_bt_mesh_adv_send(adv, cb, cb_data);
		return;
	}

	/* Complete the send callbacks so SAR segment timers and beacon timers
	 * keep running. send_start is a no-op if the proxy path started it.
	 */
	adv->ctx.cb = cb;
	adv->ctx.cb_data = cb_data;
	bt_mesh_adv_send_start(0, 0, &adv->ctx);
	bt_mesh_adv_send_end(0, &adv->ctx);
}

/* ---- RX: ignore mesh PDUs from the air ---- */
void __real_bt_mesh_net_recv(struct net_buf_simple *data, int8_t rssi,
			     enum bt_mesh_net_if net_if);

void __wrap_bt_mesh_net_recv(struct net_buf_simple *data, int8_t rssi,
			     enum bt_mesh_net_if net_if)
{
	if (gatt_only_get() && net_if == BT_MESH_NET_IF_ADV) {
		return;
	}

	__real_bt_mesh_net_recv(data, rssi, net_if);
}

/* ---- Report PDUs that had no proxy link to go out on ---- */
bool __real_bt_mesh_proxy_cli_relay(struct bt_mesh_adv *adv);

bool __wrap_bt_mesh_proxy_cli_relay(struct bt_mesh_adv *adv)
{
	bool relayed = __real_bt_mesh_proxy_cli_relay(adv);

	if (gatt_only_get() && !relayed) {
		printk("GATT-only: no proxy link, PDU dropped\n");
	}

	return relayed;
}

/* ---- Shell: dfup gatt-only [on|off] (register in the dfup command set) ---- */
int cmd_gatt_only(const struct shell *sh, size_t argc, char **argv)
{
	if (argc >= 2) {
		if (!strcmp(argv[1], "on")) {
			gatt_only_set(true);
		} else if (!strcmp(argv[1], "off")) {
			gatt_only_set(false);
		} else {
			shell_error(sh, "usage: gatt-only [on|off]");
			return -EINVAL;
		}
	}

	shell_print(sh, "GATT-only %s: mesh traffic %s", gatt_only_get() ? "on" : "off",
		    gatt_only_get() ? "only over the proxy connection"
				    : "over advertising and proxy");
	return 0;
}

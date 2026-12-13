/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * SMP over GATT, central side.
 *
 * Zephyr only ships the peripheral (server) side of the MCUmgr Bluetooth transport. This file
 * adds the missing central side so the provisioner can do what the phone app does today:
 * connect to the Distributor, find the SMP characteristic and upload the signed image to its
 * slot1_partition with MCUmgr "image upload" (upload only, no image swap).
 *
 * Flow: smp-scan -> smp-connect <index> -> smp-upload -> (optional) smp-list.
 * The Distributor application is not changed.
 */

#include <string.h>
#include <strings.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/bluetooth/mesh.h>
#include "net_watch.h"
#include <zephyr/mgmt/mcumgr/smp/smp.h>
#include <zephyr/mgmt/mcumgr/smp/smp_client.h>
#include <zephyr/mgmt/mcumgr/transport/smp.h>
#include <zephyr/mgmt/mcumgr/grp/img_mgmt/img_mgmt_client.h>

#include "smp_gatt_client.h"
#include "slot1_erase.h"

#define SCAN_MAX_DEVICES 16
#define SCAN_DEFAULT_SEC 5
#define STEP_TIMEOUT K_SECONDS(10)
#define SMP_HDR_SIZE 8
#define UPLOAD_CHUNK 480 /* multiple of MCUMGR_GRP_IMG_UPLOAD_DATA_ALIGNMENT_SIZE (4) */
#define IMAGE_LIST_MAX 4

/* MCUmgr SMP GATT characteristic */
static const struct bt_uuid_128 smp_chr_uuid = BT_UUID_INIT_128(
	BT_UUID_128_ENCODE(0xda2e7828, 0xfbce, 0x4e01, 0xae9e, 0x261174997c48));

/* ---------------------------------------------------------------------------------------- */
/* Scan                                                                                      */
/* ---------------------------------------------------------------------------------------- */

struct scan_entry {
	bt_addr_le_t addr;
	int8_t rssi;
	char name[32];
	bool has_proxy;         /* advertises Mesh Proxy service (0x1828) */
	bool has_prov;          /* advertises Mesh Provisioning service data (PB-GATT) */
	uint8_t uuid[16];
	uint16_t oob;
};

static struct scan_entry scan_list[SCAN_MAX_DEVICES];
static size_t scan_count;
static bool scan_prov_only; /* prov-scan: keep only PB-GATT devices */
static bool scan_proxy_only; /* smp-scan proxy: keep only Mesh Proxy devices */
static char scan_name_filter[24]; /* smp-scan: keep only devices whose name contains this */
static uint32_t scan_heard;  /* distinct-ish adverts seen, for diagnosis */
static struct k_spinlock scan_lock;

static bool name_cb(struct bt_data *data, void *user_data)
{
	struct scan_entry *e = user_data;

	if (data->type == BT_DATA_SVC_DATA16 && data->data_len == 2 + 16 + 2 &&
	    sys_get_le16(data->data) == BT_UUID_MESH_PROV_VAL) {
		memcpy(e->uuid, &data->data[2], 16);
		e->oob = sys_get_le16(&data->data[18]);
		e->has_prov = true;
		return true;
	}

	if (data->type == BT_DATA_SVC_DATA16 && data->data_len >= 2 &&
	    sys_get_le16(data->data) == BT_UUID_MESH_PROXY_VAL) {
		e->has_proxy = true;
		return true;
	}

	if (data->type == BT_DATA_UUID16_ALL || data->type == BT_DATA_UUID16_SOME) {
		for (size_t i = 0; i + 1 < data->data_len; i += 2) {
			if (sys_get_le16(&data->data[i]) == BT_UUID_MESH_PROXY_VAL) {
				e->has_proxy = true;
			}
		}
		return true;
	}

	if (data->type == BT_DATA_NAME_COMPLETE || data->type == BT_DATA_NAME_SHORTENED) {
		size_t len = MIN(data->data_len, sizeof(e->name) - 1);

		memcpy(e->name, data->data, len);
		e->name[len] = '\0';
		return false;
	}

	return true;
}

static void scan_cb(const bt_addr_le_t *addr, int8_t rssi, uint8_t adv_type,
		    struct net_buf_simple *buf)
{
	struct scan_entry tmp = { .rssi = rssi };
	k_spinlock_key_t key;

	bool rsp = adv_type == BT_GAP_ADV_TYPE_SCAN_RSP;

	/* Only devices we can connect to. A scan response only completes an entry (the name is
	 * usually in it).
	 */
	if (!rsp && adv_type != BT_GAP_ADV_TYPE_ADV_IND &&
	    adv_type != BT_GAP_ADV_TYPE_ADV_DIRECT_IND && adv_type != BT_GAP_ADV_TYPE_EXT_ADV) {
		return;
	}

	bt_addr_le_copy(&tmp.addr, addr);
	bt_data_parse(buf, name_cb, &tmp);

	key = k_spin_lock(&scan_lock);
	for (size_t i = 0; i < scan_count; i++) {
		if (bt_addr_le_eq(&scan_list[i].addr, addr)) {
			scan_list[i].rssi = rssi;
			scan_list[i].has_proxy |= tmp.has_proxy;
			if (tmp.name[0] != '\0') {
				memcpy(scan_list[i].name, tmp.name, sizeof(tmp.name));
			}
			k_spin_unlock(&scan_lock, key);
			return;
		}
	}
	if (!rsp) {
		scan_heard++;
	}

	/* With a name filter the name may come in the scan response, so a response can create
	 * the entry too. Without a filter only advertisements create entries.
	 */
	bool wanted;

	if (scan_proxy_only) {
		wanted = true; /* has_proxy is checked below, the UUID may be in the adv only */
	} else if (scan_name_filter[0] != '\0') {
		wanted = tmp.name[0] != '\0' && strstr(tmp.name, scan_name_filter) != NULL;
	} else {
		wanted = !rsp;
	}

	if (wanted && scan_count < ARRAY_SIZE(scan_list) && (!scan_prov_only || tmp.has_prov) &&
	    (!scan_proxy_only || tmp.has_proxy)) {
		scan_list[scan_count++] = tmp;
	}
	k_spin_unlock(&scan_lock, key);
}

/* Mesh owns the scanner while it runs, so pause it while we scan or hold a connection. */
static bool mesh_paused;

static void mesh_pause(void)
{
	if (!mesh_paused && bt_mesh_suspend() == 0) {
		mesh_paused = true;
	}
}

static void mesh_unpause(void)
{
	if (mesh_paused) {
		(void)bt_mesh_resume();
		mesh_paused = false;
	}
}

static int do_scan(const struct shell *sh, size_t argc, char **argv, bool prov_only)
{
	uint32_t seconds = SCAN_DEFAULT_SEC;
	int err = 0;

	if (argc > 1) {
		seconds = shell_strtoul(argv[1], 0, &err);
		if (err || seconds == 0 || seconds > 60) {
			shell_error(sh, "Seconds must be 1-60");
			return -EINVAL;
		}
	}

	scan_name_filter[0] = '\0';
	scan_proxy_only = false;
	if (!prov_only && argc > 2 && strcasecmp(argv[2], "proxy") == 0) {
		scan_proxy_only = true;
	} else if (!prov_only && argc > 2) {
		strncpy(scan_name_filter, argv[2], sizeof(scan_name_filter) - 1);
		scan_name_filter[sizeof(scan_name_filter) - 1] = '\0';
	}

	scan_count = 0;
	scan_heard = 0;
	scan_prov_only = prov_only;
	memset(scan_list, 0, sizeof(scan_list));

	mesh_pause();

	/* No controller duplicate filter and a 100% duty cycle: a node advertises about once a
	 * second, so a filtered or half-duty scan can miss it for a whole run. scan_cb() already
	 * merges repeats by address.
	 */
	const struct bt_le_scan_param scan_param = {
		.type = BT_LE_SCAN_TYPE_ACTIVE,
		.options = BT_LE_SCAN_OPT_NONE,
		.interval = BT_GAP_SCAN_FAST_INTERVAL,
		.window = BT_GAP_SCAN_FAST_INTERVAL,
	};

	err = bt_le_scan_start(&scan_param, scan_cb);
	if (err) {
		shell_error(sh, "Scan start failed (%d)", err);
		mesh_unpause();
		return err;
	}

	shell_print(sh, "Scanning for %u s...", seconds);
	k_sleep(K_SECONDS(seconds));
	(void)bt_le_scan_stop();
	mesh_unpause();

	if (prov_only) {
		size_t n = 0;

		shell_print(sh, "Idx  Address              RSSI  UUID                              Name");
		for (size_t i = 0; i < scan_count; i++) {
			char addr_str[BT_ADDR_LE_STR_LEN];
			char uuid_str[33];

			if (!scan_list[i].has_prov) {
				continue;
			}
			bin2hex(scan_list[i].uuid, 16, uuid_str, sizeof(uuid_str));
			bt_addr_le_to_str(&scan_list[i].addr, addr_str, sizeof(addr_str));
			shell_print(sh, "%3zu  %-19s  %4d  %s  %s", i, addr_str, scan_list[i].rssi,
				    uuid_str,
				    scan_list[i].name[0] ? scan_list[i].name : "(no name)");
			n++;
		}
		if (n == 0) {
			shell_print(sh, "No unprovisioned PB-GATT devices found (%u adverts heard)",
				    scan_heard);
		} else {
			shell_print(sh, "Provision with: dfup prov-gatt <Idx> <unicast addr>");
		}
		return 0;
	}

	if (scan_count == 0) {
		shell_print(sh, "No connectable devices found%s (%u adverts heard)",
			    scan_proxy_only ? " advertising Mesh Proxy" :
			    scan_name_filter[0] ? " with that name" : "", scan_heard);
		return 0;
	}

	shell_print(sh, "Idx  Address              RSSI  Name");
	for (size_t i = 0; i < scan_count; i++) {
		char addr_str[BT_ADDR_LE_STR_LEN];

		bt_addr_le_to_str(&scan_list[i].addr, addr_str, sizeof(addr_str));
		shell_print(sh, "%3zu  %-19s  %4d  %s%s", i, addr_str, scan_list[i].rssi,
			    scan_list[i].name[0] ? scan_list[i].name : "(no name)",
			    scan_list[i].has_proxy ? " [mesh proxy]" : "");
	}
	shell_print(sh, "Connect with: dfup smp-connect <Idx>");

	return 0;
}

int smp_gatt_cmd_scan(const struct shell *sh, size_t argc, char **argv)
{
	return do_scan(sh, argc, argv, false);
}

int smp_gatt_cmd_prov_scan(const struct shell *sh, size_t argc, char **argv)
{
	return do_scan(sh, argc, argv, true);
}

int smp_gatt_cmd_prov_gatt(const struct shell *sh, size_t argc, char **argv)
{
	uint32_t idx, addr;
	int err = 0;

	idx = shell_strtoul(argv[1], 0, &err);
	addr = shell_strtoul(argv[2], 0, &err);
	if (err || idx >= scan_count || !scan_list[idx].has_prov || addr == 0 || addr > 0x7fff) {
		shell_error(sh, "Bad index or address. Run dfup prov-scan first");
		return -EINVAL;
	}

	/* An address heard on the network but not provisioned by us is probably a leftover node */
	if (!(argc > 3 && strcmp(argv[3], "force") == 0) &&
	    !bt_mesh_cdb_node_get(addr) && net_watch_recently_seen(addr, 120 * MSEC_PER_SEC)) {
		shell_error(sh, "address 0x%04x already active on the network (leftover node?) - "
			    "use another address or reset that board. Add 'force' to override", addr);
		return -EEXIST;
	}

	err = bt_mesh_provision_gatt(scan_list[idx].uuid, 0, addr, 5);
	if (err) {
		shell_error(sh, "Provisioning failed (%d)", err);
		return err;
	}

	shell_print(sh, "Provisioning %s as 0x%04x over PB-GATT...", scan_list[idx].name, addr);
	return 0;
}

/* ---------------------------------------------------------------------------------------- */
/* Connection, discovery and subscription                                                    */
/* ---------------------------------------------------------------------------------------- */

static struct bt_conn *smp_conn;
static bt_addr_le_t target_addr;
static uint16_t smp_value_handle;
static bool smp_ready;

static K_SEM_DEFINE(conn_sem, 0, 1);
static K_SEM_DEFINE(disc_sem, 0, 1);
static K_SEM_DEFINE(sub_sem, 0, 1);
static K_SEM_DEFINE(mtu_sem, 0, 1);
static int conn_err;
static bool connecting;

static struct bt_gatt_discover_params chrc_disc_params;
static struct bt_gatt_discover_params ccc_disc_params;
static struct bt_gatt_subscribe_params sub_params;
static struct bt_gatt_exchange_params mtu_params;

static struct smp_transport smp_gatt_transport;
static struct smp_client_transport_entry smp_gatt_entry;
static struct net_buf *rx_nb;

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (!connecting || bt_addr_le_cmp(bt_conn_get_dst(conn), &target_addr) != 0) {
		return;
	}

	conn_err = err;
	connecting = false;
	k_sem_give(&conn_sem);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	if (conn != smp_conn) {
		return;
	}

	smp_ready = false;
	if (rx_nb) {
		smp_packet_free(rx_nb);
		rx_nb = NULL;
	}
	bt_conn_unref(smp_conn);
	smp_conn = NULL;
	mesh_unpause();
	printk("SMP link disconnected (reason 0x%02x)\n", reason);
}

BT_CONN_CB_DEFINE(smp_gatt_conn_cb) = {
	.connected = connected,
	.disconnected = disconnected,
};

/* A response may be split over several notifications: rebuild it using the SMP header length */
static uint8_t smp_notify_cb(struct bt_conn *conn, struct bt_gatt_subscribe_params *params,
			     const void *data, uint16_t length)
{
	if (!data) {
		return BT_GATT_ITER_STOP;
	}

	if (!rx_nb) {
		rx_nb = smp_packet_alloc();
		if (!rx_nb) {
			return BT_GATT_ITER_CONTINUE;
		}
	}

	if (net_buf_tailroom(rx_nb) < length) {
		/* Out of sync or oversized: drop the partial packet */
		smp_packet_free(rx_nb);
		rx_nb = NULL;
		return BT_GATT_ITER_CONTINUE;
	}

	net_buf_add_mem(rx_nb, data, length);

	if (rx_nb->len >= SMP_HDR_SIZE) {
		uint16_t payload = sys_get_be16(&rx_nb->data[2]);

		if (rx_nb->len >= SMP_HDR_SIZE + payload) {
			struct net_buf *done = rx_nb;

			rx_nb = NULL;
			smp_rx_req(&smp_gatt_transport, done);
		}
	}

	return BT_GATT_ITER_CONTINUE;
}

static void mtu_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_exchange_params *params)
{
	k_sem_give(&mtu_sem);
}

static void subscribed_cb(struct bt_conn *conn, uint8_t err,
			  struct bt_gatt_subscribe_params *params)
{
	conn_err = err;
	k_sem_give(&sub_sem);
}

static uint8_t chrc_disc_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
			    struct bt_gatt_discover_params *params)
{
	if (!attr) {
		/* Discovery finished without a match */
		k_sem_give(&disc_sem);
		return BT_GATT_ITER_STOP;
	}

	smp_value_handle = bt_gatt_attr_value_handle(attr);
	k_sem_give(&disc_sem);
	return BT_GATT_ITER_STOP;
}

static int smp_gatt_output(struct net_buf *nb)
{
	struct bt_conn *conn = smp_conn;
	uint16_t off = 0;
	int rc = MGMT_ERR_EOK;

	if (!conn || !smp_ready) {
		rc = MGMT_ERR_ENOENT;
		goto out;
	}

	while (off < nb->len) {
		uint16_t chunk = MIN(nb->len - off, bt_gatt_get_mtu(conn) - 3);
		int err = bt_gatt_write_without_response(conn, smp_value_handle, nb->data + off,
							 chunk, false);

		if (err == -ENOMEM || err == -EAGAIN) {
			/* ACL buffers busy: wait for the controller to drain */
			k_sleep(K_MSEC(5));
			continue;
		}
		if (err) {
			rc = MGMT_ERR_EUNKNOWN;
			break;
		}
		off += chunk;
	}
out:
	/* Always consume the buffer. The SMP client keeps its own reference for retries. */
	smp_packet_free(nb);
	return rc;
}

static uint16_t smp_gatt_get_mtu(const struct net_buf *nb)
{
	return smp_conn ? bt_gatt_get_mtu(smp_conn) - 3 : 0;
}

static int smp_gatt_transport_init(void)
{
	static bool done;
	int err;

	if (done) {
		return 0;
	}

	smp_gatt_transport.functions.output = smp_gatt_output;
	smp_gatt_transport.functions.get_mtu = smp_gatt_get_mtu;

	err = smp_transport_init(&smp_gatt_transport);
	if (err) {
		return err;
	}

	smp_gatt_entry.smpt = &smp_gatt_transport;
	smp_gatt_entry.smpt_type = SMP_USER_DEFINED_TRANSPORT;
	smp_client_transport_register(&smp_gatt_entry);
	done = true;

	return 0;
}

int smp_gatt_cmd_connect(const struct shell *sh, size_t argc, char **argv)
{
	size_t idx;
	int err = 0;

	if (smp_conn) {
		shell_error(sh, "Already connected. Run dfup smp-disconnect first");
		return -EALREADY;
	}

	idx = shell_strtoul(argv[1], 0, &err);
	if (err || idx >= scan_count) {
		shell_error(sh, "Bad index. Run dfup smp-scan first");
		return -EINVAL;
	}

	err = smp_gatt_transport_init();
	if (err) {
		shell_error(sh, "SMP transport init failed (%d)", err);
		return err;
	}

	bt_addr_le_copy(&target_addr, &scan_list[idx].addr);
	smp_value_handle = 0;
	k_sem_reset(&conn_sem);
	conn_err = 0;
	connecting = true;

	mesh_pause();

	err = bt_conn_le_create(&target_addr, BT_CONN_LE_CREATE_CONN, BT_LE_CONN_PARAM_DEFAULT,
				&smp_conn);
	if (err) {
		connecting = false;
		mesh_unpause();
		shell_error(sh, "Connect failed (%d)", err);
		return err;
	}

	if (k_sem_take(&conn_sem, STEP_TIMEOUT) || conn_err) {
		connecting = false;
		shell_error(sh, "Connection failed (timeout or err 0x%02x)", conn_err);
		if (smp_conn) {
			bt_conn_disconnect(smp_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
			/* disconnected() cleans up if the link came up; otherwise do it here */
			if (!bt_conn_get_dst(smp_conn)) {
				mesh_unpause();
			}
		}
		return -ETIMEDOUT;
	}

	/* Larger ATT MTU: more SMP data per write */
	mtu_params.func = mtu_cb;
	k_sem_reset(&mtu_sem);
	if (bt_gatt_exchange_mtu(smp_conn, &mtu_params) == 0) {
		(void)k_sem_take(&mtu_sem, STEP_TIMEOUT);
	}

	/* Find the SMP characteristic */
	chrc_disc_params.uuid = &smp_chr_uuid.uuid;
	chrc_disc_params.func = chrc_disc_cb;
	chrc_disc_params.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
	chrc_disc_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	chrc_disc_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
	k_sem_reset(&disc_sem);

	err = bt_gatt_discover(smp_conn, &chrc_disc_params);
	if (err || k_sem_take(&disc_sem, STEP_TIMEOUT) || !smp_value_handle) {
		shell_error(sh, "SMP characteristic not found on this device");
		bt_conn_disconnect(smp_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return -ENOENT;
	}

	/* Subscribe for notifications (responses). CCC handle is discovered automatically. */
	sub_params.notify = smp_notify_cb;
	sub_params.subscribe = subscribed_cb;
	sub_params.value_handle = smp_value_handle;
	sub_params.ccc_handle = 0;
	sub_params.end_handle = BT_ATT_LAST_ATTRIBUTE_HANDLE;
	sub_params.disc_params = &ccc_disc_params;
	sub_params.value = BT_GATT_CCC_NOTIFY;
	atomic_set_bit(sub_params.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);
	k_sem_reset(&sub_sem);
	conn_err = 0;

	err = bt_gatt_subscribe(smp_conn, &sub_params);
	if (err || k_sem_take(&sub_sem, STEP_TIMEOUT) || conn_err) {
		shell_error(sh, "Subscribe failed (%d / 0x%02x)", err, conn_err);
		bt_conn_disconnect(smp_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
		return -EIO;
	}

	smp_ready = true;
	shell_print(sh, "Connected, SMP ready (ATT MTU %u)", bt_gatt_get_mtu(smp_conn));
	return 0;
}

int smp_gatt_cmd_disconnect(const struct shell *sh, size_t argc, char **argv)
{
	if (!smp_conn) {
		shell_print(sh, "Not connected");
		return 0;
	}

	return bt_conn_disconnect(smp_conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
}

/* ---------------------------------------------------------------------------------------- */
/* Image upload / list                                                                       */
/* ---------------------------------------------------------------------------------------- */

static struct smp_client_object smp_client;
static struct img_mgmt_client img_client;
static struct mcumgr_image_data image_list[IMAGE_LIST_MAX];

static int smp_client_prepare(const struct shell *sh)
{
	int err;

	if (!smp_conn || !smp_ready) {
		shell_error(sh, "Not connected. Run dfup smp-scan / smp-connect first");
		return -ENOTCONN;
	}

	err = smp_client_object_init(&smp_client, SMP_USER_DEFINED_TRANSPORT);
	if (err) {
		shell_error(sh, "SMP client init failed (%d)", err);
		return err;
	}

	img_mgmt_client_init(&img_client, &smp_client, ARRAY_SIZE(image_list), image_list);
	return 0;
}

int smp_gatt_cmd_upload(const struct shell *sh, size_t argc, char **argv)
{
	static uint8_t chunk[UPLOAD_CHUNK];
	const struct flash_area *fa;
	struct mcumgr_image_upload res;
	uint32_t image_num = 0;
	size_t size, offset = 0, next_report = 0;
	int err = 0;

	if (argc > 1) {
		image_num = shell_strtoul(argv[1], 0, &err);
		if (err) {
			shell_error(sh, "Bad image number");
			return -EINVAL;
		}
	}

	err = smp_client_prepare(sh);
	if (err) {
		return err;
	}

	err = flash_area_open(PARTITION_ID(slot1_partition), &fa);
	if (err) {
		shell_error(sh, "Cannot open slot1 (%d)", err);
		return err;
	}

	err = slot1_image_size(fa, &size);
	if (err) {
		shell_error(sh, "No valid image in slot1 (%d). Upload one with mcumgr first", err);
		goto out;
	}

	err = img_mgmt_client_upload_init(&img_client, size, image_num, NULL);
	if (err) {
		shell_error(sh, "Upload init failed (%d)", err);
		goto out;
	}

	shell_print(sh, "Uploading %zu bytes to image %u on the Distributor...", size, image_num);

	while (offset < size) {
		size_t len = MIN(sizeof(chunk), size - offset);

		err = flash_area_read(fa, offset, chunk, len);
		if (err) {
			shell_error(sh, "Flash read failed at 0x%zx (%d)", offset, err);
			break;
		}

		err = img_mgmt_client_upload(&img_client, chunk, len, &res);
		if (err) {
			shell_error(sh, "Upload failed at 0x%zx (%d)", offset, err);
			break;
		}

		/* The server reports the next offset it wants. This also handles resume. */
		offset = res.image_upload_offset;

		if (offset >= next_report) {
			shell_print(sh, "  %zu%%", offset * 100 / size);
			next_report = offset + size / 10;
		}
	}

	if (!err && offset >= size) {
		shell_print(sh, "Upload complete. Run dfup smp-list to check, then continue on the "
			    "Distributor shell (mesh models dfu slot add ...).");
	}
out:
	flash_area_close(fa);
	return err;
}

int smp_gatt_cmd_list(const struct shell *sh, size_t argc, char **argv)
{
	static struct mcumgr_image_state state;
	int err = smp_client_prepare(sh);

	if (err) {
		return err;
	}

	err = img_mgmt_client_state_read(&img_client, &state);
	if (err) {
		shell_error(sh, "Image list failed (%d)", err);
		return err;
	}

	for (int i = 0; i < state.image_list_length; i++) {
		struct mcumgr_image_data *d = &state.image_list[i];

		shell_print(sh, "image %u slot %u version %s %s%s", d->img_num, d->slot_num,
			    d->version, d->flags.active ? "[active] " : "",
			    d->flags.pending ? "[pending]" : "");
	}

	return 0;
}

int smp_gatt_cmd_erase_local(const struct shell *sh, size_t argc, char **argv)
{
	bool whole = false;
	size_t erased;
	int err;

	if (argc > 1) {
		if (strcmp(argv[1], "all") != 0) {
			shell_error(sh, "Usage: dfup erase [all]");
			return -EINVAL;
		}
		whole = true;
	}

	shell_print(sh, "Erasing %s of slot1 (this can take a while)...",
		    whole ? "the whole partition" : "the image");

	err = slot1_erase(whole, &erased);
	if (err == -EBADMSG || err == -EFBIG) {
		shell_error(sh, "Image in slot1 looks damaged (%d). Use: dfup erase all", err);
		return err;
	}
	if (err) {
		shell_error(sh, "Erase failed (%d)", err);
		return err;
	}

	if (erased == 0) {
		shell_print(sh, "No image in slot1, nothing erased");
	} else {
		shell_print(sh, "Erased %zu bytes of slot1", erased);
	}

	return 0;
}

int smp_gatt_cmd_erase_remote(const struct shell *sh, size_t argc, char **argv)
{
	int err = smp_client_prepare(sh);

	if (err) {
		return err;
	}

	shell_print(sh, "Erasing slot 1 on the connected device (the whole slot)...");

	err = img_mgmt_client_erase(&img_client, 1);
	if (err) {
		shell_error(sh, "Remote erase failed (%d)", err);
		return err;
	}

	shell_print(sh, "Remote slot 1 erased. On the Distributor, run `dfud erase` to clear "
		    "its mesh DFU slot entries.");
	return 0;
}

/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Passive network monitor for mesh_dfu_provisioner_shell.
 * No Zephyr core file is changed: two mesh core functions are intercepted with the linker
 * option --wrap (see net_watch.cmake).
 *
 *  - bt_mesh_trans_recv(): called for every network PDU this node decodes with its NetKey,
 *    whatever the destination. Records per source address: last seq, message count, and how
 *    often the seq went backwards (a second node with the same address and keys).
 *  - bt_mesh_rpl_check(): only reached for PDUs addressed to this node. Counts the PDUs the
 *    real function rejected as replays.
 *
 * `dfup addr-check <addr>` is the active check: it sends one AppKey message that every node
 * answers and records the sequence numbers of all PDUs from <addr> for a few seconds, before the
 * replay check, so a second board's reply is not hidden as "Replay".
 *
 * Both wrappers call the real function and return its result unchanged. The hot path takes a
 * spinlock only: no logging or printk there. The "DUPLICATE?" warning is logged from a work item.
 */

#include <stdlib.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/shell/shell.h>
#include <zephyr/bluetooth/mesh.h>

#include "net.h"   /* subsys/bluetooth/mesh (private): struct bt_mesh_net_rx */
#include "access.h"
#include "rpl.h"
#include "net_watch.h"

/* --wrap is unreliable with link time optimization: the calls may be inlined. */
#if defined(CONFIG_LTO)
#error "APP_NET_WATCH uses linker --wrap and does not work with CONFIG_LTO. Set CONFIG_LTO=n"
#endif

LOG_MODULE_REGISTER(net_watch, LOG_LEVEL_INF);

#define ENTRIES CONFIG_APP_NET_WATCH_ENTRIES

/* A seq that drops by more than this is a second counter. Relayed and late copies of one node
 * arrive tens behind, not hundreds.
 */
#define BACK_GAP       CONFIG_APP_NET_WATCH_BACK_GAP
/* DUPLICATE? needs this many big drops inside DUP_WINDOW_MS */
#define DUP_THRESHOLD  3U
#define DUP_WINDOW_MS  60000U

/* addr-check: PDUs of one board are a few seq apart (segments, retransmissions) */
#define CLUSTER_GAP    32U
#define CAP_SEQS       16
#define OP_BLOB_INFO_GET BT_MESH_MODEL_OP_2(0x83, 0x06)

struct watch_entry {
	uint16_t addr;       /* 0 = free slot */
	uint16_t msgs;
	uint16_t back;
	uint16_t replays;
	uint32_t last_seq;
	uint32_t last_seen;  /* k_uptime_get_32() */
	uint32_t back_start; /* k_uptime_get_32() of the first big drop in the current window */
	uint8_t  old_iv:1,   /* IV index parity of the last PDU */
		 dup:1,      /* DUPLICATE? (sticky until clear) */
		 warned:1,   /* DUPLICATE? warning already queued */
		 warn_pending:1;
};

/* addr-check capture: sequence numbers of every PDU from one source */
static struct {
	bool active;
	uint16_t addr;
	uint16_t n;          /* PDUs seen, including repeats */
	uint8_t count;       /* distinct seqs stored */
	bool overflow;
	uint32_t seqs[CAP_SEQS];
} cap;

static struct watch_entry table[ENTRIES];
static struct k_spinlock lock;
static void warn_handler(struct k_work *work);
static K_WORK_DEFINE(warn_work, warn_handler);

static uint16_t sat_inc(uint16_t v)
{
	return v == UINT16_MAX ? v : v + 1;
}

/* Find the entry for @p addr or take a free one, else evict the oldest. Lock held. */
static struct watch_entry *entry_get(uint16_t addr, bool *created)
{
	struct watch_entry *free_e = NULL;
	struct watch_entry *oldest = &table[0];

	*created = false;

	for (int i = 0; i < ENTRIES; i++) {
		struct watch_entry *e = &table[i];

		if (e->addr == addr) {
			return e;
		}

		if (e->addr == 0) {
			free_e = free_e ? free_e : e;
		} else if ((int32_t)(oldest->last_seen - e->last_seen) > 0 || oldest->addr == 0) {
			oldest = e;
		}
	}

	free_e = free_e ? free_e : oldest;
	memset(free_e, 0, sizeof(*free_e));
	free_e->addr = addr;
	*created = true;

	return free_e;
}

int __real_bt_mesh_trans_recv(struct net_buf_simple *buf, struct bt_mesh_net_rx *rx);

int __wrap_bt_mesh_trans_recv(struct net_buf_simple *buf, struct bt_mesh_net_rx *rx)
{
	/* Read the fields first: the real function may modify rx. */
	const uint16_t addr = rx->ctx.addr;
	const uint32_t seq = rx->seq;
	const uint8_t old_iv = rx->old_iv;
	const bool own = (rx->net_if == BT_MESH_NET_IF_LOCAL);

	if (!own && addr != 0) {
		bool created, submit = false;
		k_spinlock_key_t key = k_spin_lock(&lock);
		struct watch_entry *e = entry_get(addr, &created);
		uint32_t now = k_uptime_get_32();

		if (cap.active && cap.addr == addr) {
			bool known = false;

			cap.n = sat_inc(cap.n);
			for (int i = 0; i < cap.count; i++) {
				known = known || (cap.seqs[i] == seq);
			}

			if (!known && cap.count < CAP_SEQS) {
				cap.seqs[cap.count++] = seq;
			} else if (!known) {
				cap.overflow = true;
			}
		}

		if (!created && e->old_iv == old_iv && seq < e->last_seq &&
		    (e->last_seq - seq) > BACK_GAP) {
			if (e->back == 0 || (now - e->back_start) > DUP_WINDOW_MS) {
				e->back = 1;
				e->back_start = now;
			} else {
				e->back = sat_inc(e->back);
			}

			if (e->back >= DUP_THRESHOLD) {
				e->dup = 1;
			}
		}

		/* A new IV index restarts the seq: keep the highest seq of the current IV only */
		if (created || e->old_iv != old_iv || seq > e->last_seq ||
		    (e->last_seq - seq) > BACK_GAP) {
			e->last_seq = seq;
		}

		e->old_iv = old_iv;
		e->msgs = sat_inc(e->msgs);
		e->last_seen = now;

		if (e->dup && !e->warned) {
			e->warned = 1;
			e->warn_pending = 1;
			submit = true;
		}

		k_spin_unlock(&lock, key);

		if (submit) {
			k_work_submit(&warn_work);
		}
	}

	return __real_bt_mesh_trans_recv(buf, rx);
}

bool __real_bt_mesh_rpl_check(struct bt_mesh_net_rx *rx, struct bt_mesh_rpl **match, bool bridge);

bool __wrap_bt_mesh_rpl_check(struct bt_mesh_net_rx *rx, struct bt_mesh_rpl **match, bool bridge)
{
	const uint16_t addr = rx->ctx.addr;
	bool replay = __real_bt_mesh_rpl_check(rx, match, bridge);

	if (replay && addr != 0) {
		bool created;
		k_spinlock_key_t key = k_spin_lock(&lock);
		struct watch_entry *e = entry_get(addr, &created);

		e->replays = sat_inc(e->replays);
		if (created) {
			e->last_seen = k_uptime_get_32();
		}

		k_spin_unlock(&lock, key);
	}

	return replay;
}

/* Logs outside the spinlock. Addresses are copied out under the lock first. */
static void warn_handler(struct k_work *work)
{
	uint16_t addrs[ENTRIES];
	int n = 0;
	k_spinlock_key_t key = k_spin_lock(&lock);

	for (int i = 0; i < ENTRIES; i++) {
		if (table[i].addr && table[i].warn_pending) {
			table[i].warn_pending = 0;
			addrs[n++] = table[i].addr;
		}
	}

	k_spin_unlock(&lock, key);

	for (int i = 0; i < n; i++) {
		LOG_WRN("0x%04x: sequence number dropped by more than %u, %u times in %u s - "
			"DUPLICATE? (another node with the same address and keys). "
			"See dfup net-watch, dfup addr-check",
			addrs[i], BACK_GAP, DUP_THRESHOLD, DUP_WINDOW_MS / MSEC_PER_SEC);
	}
}

bool net_watch_recently_seen(uint16_t addr, uint32_t window_ms)
{
	bool seen = false;
	k_spinlock_key_t key = k_spin_lock(&lock);

	for (int i = 0; i < ENTRIES; i++) {
		if (table[i].addr == addr) {
			seen = (k_uptime_get_32() - table[i].last_seen) <= window_ms;
			break;
		}
	}

	k_spin_unlock(&lock, key);

	return seen;
}

int net_watch_cmd(const struct shell *sh, size_t argc, char **argv)
{
	struct watch_entry snap[ENTRIES];
	k_spinlock_key_t key;
	uint32_t now;
	int shown = 0;

	if (argc > 1) {
		if (strcmp(argv[1], "clear") != 0) {
			shell_error(sh, "Usage: dfup net-watch [clear]");
			return -EINVAL;
		}

		key = k_spin_lock(&lock);
		memset(table, 0, sizeof(table));
		k_spin_unlock(&lock, key);
		shell_print(sh, "Network watch cleared");
		return 0;
	}

	key = k_spin_lock(&lock);
	memcpy(snap, table, sizeof(snap));
	k_spin_unlock(&lock, key);
	now = k_uptime_get_32();

	shell_print(sh, "Addr    Msgs   LastSeq   Back  Replays  Age(s)  Note");
	for (int i = 0; i < ENTRIES; i++) {
		const struct watch_entry *e = &snap[i];
		const char *cdb;

		if (!e->addr) {
			continue;
		}

		cdb = bt_mesh_cdb_node_get(e->addr) ? "in CDB" : "not in CDB";
		shell_print(sh, "0x%04x  %5u  0x%06x  %4u  %7u  %6u  %s%s", e->addr, e->msgs,
			    e->last_seq, e->back, e->replays, (now - e->last_seen) / MSEC_PER_SEC,
			    cdb, e->dup ? ", DUPLICATE?" : "");
		shown++;
	}

	if (!shown) {
		shell_print(sh, "(nothing heard yet)");
	}

	return 0;
}

static int cmp_u32(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return (x > y) - (x < y);
}

/*
 * dfup addr-check <addr> [app_idx] [ms]
 * Sends BLOB Information Get (answered by the BLOB Transfer Server of every target) from the
 * local Health Server model and records the seq of every PDU from <addr> meanwhile.
 * Config messages (device key) cannot be used: only the node holding that key answers.
 */
int net_watch_addr_check_cmd(const struct shell *sh, size_t argc, char **argv)
{
	static bool bind_told;
	struct bt_mesh_msg_ctx ctx;
	const struct bt_mesh_elem *elem;
	const struct bt_mesh_model *mod;
	uint32_t addr, app_idx = 0, wait_ms = CONFIG_APP_NET_WATCH_CHECK_MS;
	uint32_t seqs[CAP_SEQS];
	uint16_t n;
	uint8_t count, status = 0;
	bool overflow;
	k_spinlock_key_t key;
	int err = 0;

	addr = shell_strtoul(argv[1], 0, &err);
	if (argc > 2) {
		app_idx = shell_strtoul(argv[2], 0, &err);
	}
	if (argc > 3) {
		wait_ms = shell_strtoul(argv[3], 0, &err);
	}

	if (err || !BT_MESH_ADDR_IS_UNICAST(addr) || app_idx > 0xfff || wait_ms < 500 ||
	    wait_ms > 60000) {
		shell_error(sh, "Usage: dfup addr-check <unicast addr> [app_idx] [ms 500..60000]");
		return -EINVAL;
	}

	if (!bt_mesh_is_provisioned()) {
		shell_error(sh, "No network. Run: dfup net-init");
		return -ENODEV;
	}

	elem = bt_mesh_elem_find(bt_mesh_primary_addr());
	mod = elem ? bt_mesh_model_find(elem, BT_MESH_MODEL_ID_HEALTH_SRV) : NULL;
	if (!mod) {
		shell_error(sh, "Local Health Server model not found");
		return -ENOENT;
	}

	/* bt_mesh_model_send() needs the sending model bound to the app key. Bind it once. */
	if (!bt_mesh_model_has_key(mod, app_idx)) {
		err = bt_mesh_cfg_cli_mod_app_bind(0, bt_mesh_primary_addr(), bt_mesh_primary_addr(),
						   app_idx, BT_MESH_MODEL_ID_HEALTH_SRV, &status);
		if (err || status) {
			shell_error(sh, "Local Health Server bind to AppKey %u failed "
				    "(err %d, status %u). Is the AppKey on this node?",
				    (uint32_t)app_idx, err, status);
			return err ? err : -EIO;
		}

		if (!bind_told) {
			bind_told = true;
			shell_print(sh, "Bound the local Health Server to AppKey %u (kept in "
				    "settings). Used only to send this probe", (uint32_t)app_idx);
		}
	}

	key = k_spin_lock(&lock);
	memset(&cap, 0, sizeof(cap));
	cap.addr = addr;
	cap.active = true;
	k_spin_unlock(&lock, key);

	ctx = (struct bt_mesh_msg_ctx)BT_MESH_MSG_CTX_INIT_APP(app_idx, addr);
	BT_MESH_MODEL_BUF_DEFINE(msg, OP_BLOB_INFO_GET, 0);
	bt_mesh_model_msg_init(&msg, OP_BLOB_INFO_GET);

	err = bt_mesh_model_send(mod, &ctx, &msg, NULL, NULL);
	if (err) {
		key = k_spin_lock(&lock);
		cap.active = false;
		k_spin_unlock(&lock, key);
		shell_error(sh, "Send failed (%d)", err);
		return err;
	}

	shell_print(sh, "Probe sent to 0x%04x, listening %u ms...", (uint32_t)addr, wait_ms);
	k_sleep(K_MSEC(wait_ms));

	key = k_spin_lock(&lock);
	cap.active = false;
	n = cap.n;
	count = cap.count;
	overflow = cap.overflow;
	memcpy(seqs, cap.seqs, sizeof(seqs));
	k_spin_unlock(&lock, key);

	if (count == 0) {
		shell_print(sh, "No PDU from 0x%04x in %u ms: node unreachable, LPN asleep (try a "
			    "longer [ms]), or its BLOB server is not bound to AppKey %u",
			    (uint32_t)addr, wait_ms, (uint32_t)app_idx);
		return 0;
	}

	qsort(seqs, count, sizeof(seqs[0]), cmp_u32);

	uint32_t first[2] = {seqs[0], 0}, last[2] = {seqs[0], 0};
	int clusters = 1;

	for (int i = 1; i < count; i++) {
		if (seqs[i] - seqs[i - 1] > CLUSTER_GAP) {
			if (clusters < 2) {
				first[1] = seqs[i];
			}
			clusters++;
		}

		if (clusters <= 2) {
			last[clusters - 1] = seqs[i];
		}
	}

	if (clusters == 1) {
		shell_print(sh, "0x%04x: 1 responder (%u PDUs, seq 0x%06x..0x%06x)%s", (uint32_t)addr,
			    n, first[0], last[0], overflow ? ", more than 16 distinct seqs" : "");
	} else {
		shell_print(sh, "0x%04x: %d%s responders (seq 0x%06x..0x%06x / 0x%06x..0x%06x) - "
			    "duplicate address", (uint32_t)addr, clusters, clusters > 2 ? "+" : "",
			    first[0], last[0], first[1], last[1]);
		shell_print(sh, "Power off or `mesh reset-local` the other board, then check again");
	}

	return 0;
}

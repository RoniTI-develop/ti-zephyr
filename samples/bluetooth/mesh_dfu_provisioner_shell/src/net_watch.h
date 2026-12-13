/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef NET_WATCH_H
#define NET_WATCH_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/shell/shell.h>

#if defined(CONFIG_APP_NET_WATCH)

/* `dfup net-watch [clear]`: print or clear the table of sources heard on the network. */
int net_watch_cmd(const struct shell *sh, size_t argc, char **argv);

/* `dfup addr-check <addr> [app_idx] [ms]`: probe an address and count responders by seq. */
int net_watch_addr_check_cmd(const struct shell *sh, size_t argc, char **argv);

/* True if a PDU from @p addr was heard within the last @p window_ms milliseconds. */
bool net_watch_recently_seen(uint16_t addr, uint32_t window_ms);

#define NET_WATCH_CMD \
	SHELL_CMD_ARG(net-watch, NULL, \
		      "[clear]  Sources heard on the network (seq, replays, DUPLICATE?)", \
		      net_watch_cmd, 1, 1), \
	SHELL_CMD_ARG(addr-check, NULL, \
		      "<addr> [app_idx] [ms]  Probe an address: how many boards answer?", \
		      net_watch_addr_check_cmd, 2, 2),
#else

static inline bool net_watch_recently_seen(uint16_t addr, uint32_t window_ms)
{
	return false;
}

#define NET_WATCH_CMD
#endif

#endif /* NET_WATCH_H */

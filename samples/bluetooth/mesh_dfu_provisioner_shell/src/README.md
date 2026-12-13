# GATT-only (phone-like) mode for mesh_dfu_provisioner_shell - no core changes

Zephyr core files are NOT modified. Three mesh core functions are redirected by
the linker (--wrap) to wrappers in the sample:

| Wrapped function | Wrapper does (when GATT-only is on) |
|---|---|
| bt_mesh_adv_send | nothing goes on air; send callbacks completed so SAR/beacon timers run |
| bt_mesh_net_recv | drops PDUs received over advertising (net_if ADV) |
| bt_mesh_proxy_cli_relay | prints "GATT-only: no proxy link, PDU dropped" if no proxy link took it |

When GATT-only is off, every wrapper just calls the original function.

## Files (all in the sample)
- src/gatt_only.c      wrappers + shell handler cmd_gatt_only()
- src/gatt_only.cmake  adds the source, private mesh include dir, -Wl,--wrap options
- Kconfig.gatt_only    CONFIG_APP_GATT_ONLY (copy into the sample Kconfig)

## Integrate
1. Copy gatt_only.c and gatt_only.cmake into samples/bluetooth/mesh_dfu_provisioner_shell/src/
2. Sample Kconfig: add the APP_GATT_ONLY block (before source "Kconfig.zephyr").
3. CMakeLists.txt (after target_sources): include(${CMAKE_CURRENT_SOURCE_DIR}/src/gatt_only.cmake)
   If CMakeLists uses FILE(GLOB src/*.c), keep gatt_only.c out of src/ (e.g. src/gatt/)
   so it is not added twice.
4. In the dfup command set:
       int cmd_gatt_only(const struct shell *sh, size_t argc, char **argv);
       SHELL_CMD_ARG(gatt-only, NULL, "[on|off] phone-like: proxy only", cmd_gatt_only, 1, 1),
5. prj.conf: CONFIG_APP_GATT_ONLY=y and CONFIG_BT_MESH_STATISTIC=y

## Verified (upstream Zephyr v3.7.0 = TI simplelink-zephyr v3.7.0-ti-9.10 for these files)
- Builds on native_sim/native/64 with no warnings in gatt_only.c; core tree unchanged.
- In the final binary: bt_mesh_net_send() calls __wrap_bt_mesh_adv_send and
  __wrap_bt_mesh_proxy_cli_relay; bt_mesh_scan_cb() calls __wrap_bt_mesh_net_recv.
- NOT run on hardware.

## Limits
- Mesh beacons and PB-ADV received over the air are still processed (static code in
  adv.c, cannot be wrapped). Harmless for the test.
- --wrap only works for calls between object files; all current callers qualify.
  Re-check after a Zephyr upgrade (grep callers of the three functions).
- Uses private mesh headers (adv.h, net.h): may need small changes on Zephyr 4.x.

## Test (Distributor 0x0002 as proxy)
    mesh target dst 0x0002
    mesh models cfg gatt-proxy on
    mesh proxy connect 0
    dfup gatt-only on
    mesh stat clear
    mesh target dst 0x0004
    mesh models cfg get-comp
    mesh stat get            # expect adv 0, proxy > 0
Negative: mesh proxy disconnect 0, then any cfg command -> "GATT-only: no proxy link".

# Network monitor (dfup net-watch) - no core changes

Passive table of the source addresses heard on the network. Two mesh core functions are
redirected by the linker (--wrap). Both wrappers call the original and return its result unchanged.

| Wrapped function | Wrapper does |
|---|---|
| bt_mesh_trans_recv | per source: last seq, message count, "back" count (seq dropped by more than CONFIG_APP_NET_WATCH_BACK_GAP, default 256); also feeds the addr-check capture, before the real call |
| bt_mesh_rpl_check | counts the PDUs the real function rejected as replay (only PDUs addressed to this node) |

The hot path takes a spinlock only. "DUPLICATE?" is set when back reaches 3 inside 60 s. It is
sticky until `dfup net-watch clear` and logged once per address from a work item. Relayed and late
copies are tens behind, so the 256 gap avoids false alarms on a busy node such as the Distributor.

`dfup addr-check <addr> [app_idx] [ms]` is the active check. It sends BLOB Information Get from the
local Health Server model (bound once to the AppKey, kept in settings) and records up to 16 distinct
seqs from <addr> for [ms] (default CONFIG_APP_NET_WATCH_CHECK_MS = 5000). Seqs more than 32 apart
count as separate boards: "1 responder" or "2+ responders ... duplicate address". The capture runs
before the replay check. An LPN answers only after a poll, so use a longer [ms].
The target must have its BLOB Transfer Server (0x1400) bound to the AppKey, or it does not answer:
"No PDU from 0x0003 ... its BLOB server is not bound to AppKey 0". Fix with
`mesh models cfg model app-bind <addr> 0 0x1400`.
Verified on hardware (one board per address): 0x0002 and 0x0003 give "1 responder (2 PDUs, ...)".
The "2+ responders" case (old board with the same address) is not verified yet.

## Files (all in the sample)
- src/net_watch.c      wrappers, table, shell handlers net_watch_cmd() and net_watch_addr_check_cmd()
- src/net_watch.h      API and the NET_WATCH_CMD shell macro
- src/net_watch.cmake  adds the source, private mesh include dir, -Wl,--wrap options
- Kconfig              CONFIG_APP_NET_WATCH (default y), CONFIG_APP_NET_WATCH_ENTRIES (default 16),
                       CONFIG_APP_NET_WATCH_BACK_GAP (default 256), CONFIG_APP_NET_WATCH_CHECK_MS (default 5000)

`dfup prov-gatt <idx> <addr> [force]` uses net_watch_recently_seen() (120 s window) to refuse an
address that is active but not in the CDB.

## Limits
- CONFIG_LTO must be off. --wrap is unreliable with LTO, so the build stops with #error.
- Uses private mesh headers (net.h, rpl.h): may need changes on a Zephyr upgrade.
- addr-check needs a Health Server model on the primary element and the private access.h.
- bt_mesh_rpl_check() has a third parameter (bridge) on Zephyr 4.x. The 3.7 signature differs.

## Cost (lp_em_cc2745r10_q1, 16 entries)
One entry is 24 B, so the table is 384 B. In total RAM +472 B, flash +3868 B, compared with
CONFIG_APP_NET_WATCH=n.

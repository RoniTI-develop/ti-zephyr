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

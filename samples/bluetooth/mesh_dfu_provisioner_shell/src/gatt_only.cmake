# GATT-only (phone-like) test mode. Include from the sample CMakeLists.txt:
#   include(${CMAKE_CURRENT_SOURCE_DIR}/src/gatt_only.cmake)
# No Zephyr core file is modified: the linker redirects three mesh functions
# to the wrappers in gatt_only.c.
if(CONFIG_APP_GATT_ONLY)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/gatt_only.c)
  # Private mesh headers (adv.h, net.h) for struct bt_mesh_adv / net_if.
  target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/bluetooth/mesh)
  zephyr_link_libraries(
    -Wl,--wrap=bt_mesh_adv_send
    -Wl,--wrap=bt_mesh_net_recv
    -Wl,--wrap=bt_mesh_proxy_cli_relay
  )
endif()

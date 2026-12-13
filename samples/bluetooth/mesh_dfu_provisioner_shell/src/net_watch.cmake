# Passive network monitor (dfup net-watch). Include from the sample CMakeLists.txt:
#   include(${CMAKE_CURRENT_SOURCE_DIR}/src/net_watch.cmake)
# No Zephyr core file is modified: the linker redirects two mesh functions to the wrappers
# in net_watch.c.
if(CONFIG_APP_NET_WATCH)
  target_sources(app PRIVATE ${CMAKE_CURRENT_LIST_DIR}/net_watch.c)
  # Private mesh headers (net.h, rpl.h) for struct bt_mesh_net_rx and bt_mesh_rpl_check().
  target_include_directories(app PRIVATE ${ZEPHYR_BASE}/subsys/bluetooth/mesh)
  zephyr_link_libraries(
    -Wl,--wrap=bt_mesh_trans_recv
    -Wl,--wrap=bt_mesh_rpl_check
  )
endif()

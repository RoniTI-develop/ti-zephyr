# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(mesh_dfu_provisioner_shell)

include(${CMAKE_CURRENT_SOURCE_DIR}/../mesh_dfu_common/CMakeLists.txt)
target_include_directories(app PRIVATE ${MESH_DFU_COMMON_DIR}/include)

target_sources(app PRIVATE
  src/board.c
  src/main.c
  src/provisioner.c
  src/smp_gatt_client.c
  ${MESH_DFU_COMMON_DIR}/src/slot1_erase.c
)

# GATT-only test mode (adds src/gatt_only.c and the linker --wrap options)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/gatt_only.cmake)

# Passive network monitor (adds src/net_watch.c and the linker --wrap options)
include(${CMAKE_CURRENT_SOURCE_DIR}/src/net_watch.cmake)

# img_mgmt_client.h includes <bootutil/image.h>
target_link_libraries(app PRIVATE MCUBOOT_BOOTUTIL)

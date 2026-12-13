# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
set(QEMU_EXTRA_FLAGS -s)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(mesh)

include(${ZEPHYR_BASE}/samples/bluetooth/mesh_dfu_common/CMakeLists.txt)
target_include_directories(app PRIVATE ${MESH_DFU_COMMON_DIR}/include)

target_sources(app PRIVATE
  src/main.c
  src/ext_flash.c
  ${MESH_DFU_COMMON_DIR}/src/dfu_target.c
)

target_sources(app PRIVATE src/board.c)

if (CONFIG_BUILD_WITH_TFM)
  target_include_directories(app PRIVATE
    $<TARGET_PROPERTY:tfm,TFM_BINARY_DIR>/api_ns/interface/include
  )
endif()

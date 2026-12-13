# SPDX-License-Identifier: Apache-2.0

# Mesh DFU Common library
# This provides common DFU target functionality for Mesh DFU samples

set(MESH_DFU_COMMON_DIR ${ZEPHYR_BASE}/samples/bluetooth/mesh_dfu_common)

# To use this in your sample, include this file and add:
# target_include_directories(app PRIVATE ${MESH_DFU_COMMON_DIR}/include)
# target_sources(app PRIVATE ${MESH_DFU_COMMON_DIR}/src/dfu_target.c)

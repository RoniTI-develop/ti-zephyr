/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef SLOT1_ERASE_H
#define SLOT1_ERASE_H

#include <stdbool.h>
#include <stddef.h>
#include <zephyr/storage/flash_map.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Size in bytes of the signed MCUboot image stored in @p fa (header + image + TLVs).
 *
 * @retval 0       success
 * @retval -ENOENT no MCUboot image header in the area
 * @retval -EBADMSG TLV area not found where the header says it is
 * @retval -EFBIG  the image does not fit in the area
 */
int slot1_image_size(const struct flash_area *fa, size_t *size);

/**
 * Erase the image uploaded into slot1_partition.
 *
 * @param whole  true: erase the whole partition. false: erase only the image extent,
 *               rounded up to the flash erase page.
 * @param erased Receives the number of bytes erased (0 if nothing was erased). May be NULL.
 *
 * @retval 0       success (check @p erased: 0 means there was no image to erase)
 * @retval -errno  flash access failed
 */
int slot1_erase(bool whole, size_t *erased);

#ifdef __cplusplus
}
#endif

#endif /* SLOT1_ERASE_H */

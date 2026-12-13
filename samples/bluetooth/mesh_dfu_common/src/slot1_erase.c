/*
 * Copyright (c) 2025 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr/kernel.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>
#include <bootutil/image.h>

#include "slot1_erase.h"

int slot1_image_size(const struct flash_area *fa, size_t *size)
{
	struct image_header hdr;
	struct image_tlv_info tlv;
	off_t off;
	int err;

	err = flash_area_read(fa, 0, &hdr, sizeof(hdr));
	if (err) {
		return err;
	}

	if (hdr.ih_magic != IMAGE_MAGIC) {
		return -ENOENT; /* no MCUboot image in the area */
	}

	off = hdr.ih_hdr_size + hdr.ih_img_size + hdr.ih_protect_tlv_size;

	err = flash_area_read(fa, off, &tlv, sizeof(tlv));
	if (err) {
		return err;
	}

	if (tlv.it_magic != IMAGE_TLV_INFO_MAGIC) {
		return -EBADMSG;
	}

	*size = off + tlv.it_tlv_tot;
	if (*size > fa->fa_size) {
		return -EFBIG;
	}

	return 0;
}

int slot1_erase(bool whole, size_t *erased)
{
	const struct flash_area *fa;
	struct flash_pages_info page;
	size_t len = 0;
	int err;

	if (erased) {
		*erased = 0;
	}

	err = flash_area_open(FIXED_PARTITION_ID(slot1_partition), &fa);
	if (err) {
		return err;
	}

	if (whole) {
		len = fa->fa_size;
	} else {
		size_t size;

		err = slot1_image_size(fa, &size);
		if (err == -ENOENT) {
			/* Nothing was uploaded: nothing to erase */
			err = 0;
			goto out;
		}
		if (err) {
			/* Header is there but the image looks damaged: leave it to `erase all` */
			goto out;
		}

		err = flash_get_page_info_by_offs(flash_area_get_device(fa),
						  fa->fa_off + size - 1, &page);
		if (err) {
			goto out;
		}

		/* Round the image end up to the end of its erase page */
		len = MIN((size_t)(page.start_offset + page.size - fa->fa_off), fa->fa_size);
	}

	err = flash_area_erase(fa, 0, len);
	if (!err && erased) {
		*erased = len;
	}
out:
	flash_area_close(fa);
	return err;
}

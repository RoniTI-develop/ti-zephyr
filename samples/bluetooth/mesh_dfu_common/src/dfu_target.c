/*
 * Copyright (c) 2025, Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/mesh.h>
#include <zephyr/bluetooth/mesh/dfu.h>
#include <zephyr/bluetooth/mesh/dfu_metadata.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>

LOG_MODULE_REGISTER(dfu_target, LOG_LEVEL_INF);

/*
 * Firmware ID reported to the Distributor (12 bytes, little-endian).
 * It must equal the firmware_id produced by mesh_dfu_fw_archive_generator.py:
 *
 *   byte 0     fw_core_type (0x01 = application core)
 *   byte 1     major
 *   byte 2     minor
 *   byte 3-4   revision
 *   byte 5-8   build_num
 *   byte 9-11  fw_size (24 bit): length of the signed image file
 *              (header + image + protected TLVs + TLVs, without padding/trailer)
 */
#define FWID_LEN            12
#define FWID_CORE_TYPE_APP  0x01

#define IMAGE_TLV_INFO_MAGIC       0x6907
#define IMAGE_TLV_PROT_INFO_MAGIC  0x6908

static struct bt_mesh_blob_io_flash *blob_io_fs;
static uint8_t fwid[FWID_LEN];
static struct bt_mesh_dfu_img dfu_imgs[] = {
    {
        .fwid = fwid,
        .fwid_len = FWID_LEN,
    }
};

/*
 * BLOB IO wrapper: erase the image area in the background, one sector at a time.
 *
 * The stock blob_io_flash block_start() erases the block from the BLOB server, i.e. from the
 * BT RX thread, which drains the HCI events. With 64 KB flash pages this took 1.2-1.6 s per
 * block ("Failed to send pkt type 4", LPN lost its Friend). Here, when the DFU starts, the
 * whole image area is erased from the system work queue: one 4 KB sector per step, then a gap
 * (CONFIG_APP_DFU_ERASE_GAP_MS) so other work queue users get the CPU. The SPI NOR driver
 * sleeps (k_sleep in spi_nor_wait_until_ready) while the flash is busy, so no thread is blocked
 * for a whole erase. block_start() then only checks that its sectors are already erased.
 *
 * erase_next    : sectors below it were erased (by the background work or inline)
 * consumed_end  : sectors below it belong to blocks that were already started (written to), so
 *                 they must never be erased again by the background work. A repeated Block
 *                 Start for such a block erases inline instead of writing over programmed flash.
 * Everything is protected by erase_lock; the lock is held across one sector erase (~50 ms), the
 * same bound as the SPI NOR driver's own semaphore. The stock callbacks use CONTAINER_OF(io),
 * so they must always get the stock io.
 */
#ifdef CONFIG_APP_DFU_PRE_ERASE
#define STOCK_IO         (&blob_io_fs->io)
#define ERASE_SECTOR     4096U /* SPI NOR sector (4K erase) */
#define ERASE_WAIT_LOG_MS 2U

/* A block must not share a sector with its neighbour, or its erase would wipe that block */
BUILD_ASSERT(CONFIG_BT_MESH_BLOB_BLOCK_SIZE_MIN % ERASE_SECTOR == 0,
             "APP_DFU_PRE_ERASE needs BT_MESH_BLOB_BLOCK_SIZE_MIN to be a multiple of 4096");

static struct bt_mesh_blob_io blob_io_wrap;

static struct k_work_delayable erase_work;

/* The erase work runs on the system work queue, or on its own queue (APP_DFU_ERASE_OWN_WQ) so
 * that users of the system work queue (the Friend timers) are not held during a sector erase.
 */
#ifdef CONFIG_APP_DFU_ERASE_OWN_WQ
BUILD_ASSERT(CONFIG_APP_DFU_ERASE_WQ_PRIO >= 0 &&
             CONFIG_APP_DFU_ERASE_WQ_PRIO <= K_LOWEST_APPLICATION_THREAD_PRIO,
             "APP_DFU_ERASE_WQ_PRIO must be a preemptible priority");

static K_THREAD_STACK_DEFINE(erase_wq_stack, CONFIG_APP_DFU_ERASE_WQ_STACK_SIZE);
static struct k_work_q erase_wq;
#define ERASE_WQ (&erase_wq)
#else
#define ERASE_WQ (&k_sys_work_q)
#endif
static const struct flash_area *erase_fa;
static K_MUTEX_DEFINE(erase_lock);
static size_t erase_next, erase_end, consumed_end;
static size_t erase_limit;     /* image area size: slot size rounded down to a sector */
static bool erase_active;      /* background work is running / scheduled */
#ifdef CONFIG_APP_DFU_ERASE_PACED
/* The erase handler is running (read without the lock by wrap_wr, a stale value is harmless) */
static volatile bool erase_running;
#endif
static bool erase_session;     /* a DFU was started with begin(); not set after a recover */
static uint32_t erase_t0;
static uint32_t erase_count;

static void erase_work_fn(struct k_work *work)
{
    uint32_t sectors, ms;
    int err = 0;

#ifdef CONFIG_APP_DFU_ERASE_PACED
    erase_running = true;
#endif
    k_mutex_lock(&erase_lock, K_FOREVER);
    if (!erase_active) {
#ifdef CONFIG_APP_DFU_ERASE_PACED
        erase_running = false;
#endif
        k_mutex_unlock(&erase_lock);
        return;
    }

    /* Sectors of blocks that were already started are in use: never erase them */
    if (erase_next < consumed_end) {
        erase_next = consumed_end;
    }

    if (erase_next < erase_end) {
        err = flash_area_erase(erase_fa, blob_io_fs->offset + erase_next, ERASE_SECTOR);
        if (err == 0) {
            erase_next += ERASE_SECTOR;
            erase_count++;
        }
    }

    if (err) {
        LOG_ERR("bg erase failed at 0x%x (err %d), block_start will erase inline",
                (unsigned)erase_next, err);
        erase_active = false;
    } else if (erase_next < erase_end) {
#ifdef CONFIG_APP_DFU_ERASE_PACED
        /* Idle fallback: the next sector is normally erased right after the next chunk write
         * (wrap_wr). This timer only keeps the erase moving when no chunk arrives.
         */
        k_work_schedule_for_queue(ERASE_WQ, &erase_work, K_MSEC(CONFIG_APP_DFU_ERASE_IDLE_MS));
#else
        k_work_schedule_for_queue(ERASE_WQ, &erase_work, K_MSEC(CONFIG_APP_DFU_ERASE_GAP_MS));
#endif
    } else {
        erase_active = false;
        sectors = erase_count;
        ms = k_uptime_get_32() - erase_t0;
        LOG_INF("bg erase done %u sectors in %u ms", sectors, ms);
    }
#ifdef CONFIG_APP_DFU_ERASE_PACED
    erase_running = false;
#endif
    k_mutex_unlock(&erase_lock);
}

/* DFU accepted (Update Start): erase the image area in the background */
static void erase_begin(struct net_buf_simple *metadata)
{
    size_t size = 0;

#ifdef CONFIG_BT_MESH_DFU_METADATA
    struct net_buf_simple_state state;
    struct bt_mesh_dfu_metadata md;

    net_buf_simple_save(metadata, &state);
    if (bt_mesh_dfu_metadata_decode(metadata, &md) == 0) {
        size = md.fw_size;
    }
    net_buf_simple_restore(metadata, &state);
#endif

    if (erase_fa == NULL) {
        return;
    }

    k_mutex_lock(&erase_lock, K_FOREVER);
    erase_next = 0;
    consumed_end = 0;
    erase_count = 0;
    erase_end = MIN(ROUND_UP(size, ERASE_SECTOR), erase_limit);
    erase_session = true;
    erase_t0 = k_uptime_get_32();
    erase_active = erase_end > 0;
    LOG_INF("bg erase start size=%u", (unsigned)size);
    if (erase_active) {
        k_work_reschedule_for_queue(ERASE_WQ, &erase_work, K_NO_WAIT);
    }
    k_mutex_unlock(&erase_lock);
}

/* BLOB size is known (stream opened): make sure the erased area covers it */
static void erase_extend(size_t blob_size)
{
    size_t want = MIN(ROUND_UP(blob_size, ERASE_SECTOR), erase_limit);

    k_mutex_lock(&erase_lock, K_FOREVER);
    if (erase_session && want > erase_end) {
        erase_end = want;
        if (!erase_active && erase_next < erase_end) {
            erase_active = true;
            k_work_reschedule_for_queue(ERASE_WQ, &erase_work, K_NO_WAIT);
        }
    }
    k_mutex_unlock(&erase_lock);
}

/* DFU ended / cancelled / stream closed */
static void erase_stop(void)
{
    k_mutex_lock(&erase_lock, K_FOREVER);
    erase_active = false;
    erase_session = false;
    k_work_cancel_delayable(&erase_work);
    k_mutex_unlock(&erase_lock);
}

static int wrap_open(const struct bt_mesh_blob_io *io, const struct bt_mesh_blob_xfer *xfer,
                     enum bt_mesh_blob_io_mode mode)
{
    if (mode == BT_MESH_BLOB_WRITE) {
        erase_extend(xfer->size);
    }

    return STOCK_IO->open(STOCK_IO, xfer, mode);
}

static void wrap_close(const struct bt_mesh_blob_io *io, const struct bt_mesh_blob_xfer *xfer)
{
    erase_stop();

    STOCK_IO->close(STOCK_IO, xfer);
}

static int wrap_block_start(const struct bt_mesh_blob_io *io, const struct bt_mesh_blob_xfer *xfer,
                            const struct bt_mesh_blob_block *block)
{
    size_t bs = ROUND_DOWN(block->offset, ERASE_SECTOR);
    size_t be = ROUND_UP(block->offset + block->size, ERASE_SECTOR);
    size_t from;
    uint32_t t0;
    int err = 0;

    if (erase_fa == NULL) {
        return STOCK_IO->block_start(STOCK_IO, xfer, block);
    }

    k_mutex_lock(&erase_lock, K_FOREVER);

    if (be <= erase_next && bs >= consumed_end) {
        LOG_INF("block %u: pre-erased, skip", block->number);
    } else {
        /* Sectors below erase_next that no block has used yet are still clean */
        from = (bs >= consumed_end && erase_next > bs) ? erase_next : bs;
        t0 = k_uptime_get_32();
        if (from < be) {
            err = flash_area_erase(erase_fa, blob_io_fs->offset + from, be - from);
        }
        LOG_INF("block %u: inline erase %u ms (%u sectors, err %d)", block->number,
                k_uptime_get_32() - t0, (unsigned)((be - from) / ERASE_SECTOR), err);
        if (err == 0 && be > erase_next) {
            erase_next = be;
        }
    }

    /* Consumed: the block is written from now on, a repeated Block Start must erase inline */
    if (err == 0 && be > consumed_end) {
        consumed_end = be;
    }

    k_mutex_unlock(&erase_lock);

    return err;
}

static int wrap_wr(const struct bt_mesh_blob_io *io, const struct bt_mesh_blob_xfer *xfer,
                   const struct bt_mesh_blob_block *block, const struct bt_mesh_blob_chunk *chunk)
{
    bool was_active = erase_active;
#ifdef CONFIG_APP_DFU_TIMING_LOG
    enum pm_device_state pm_state = PM_DEVICE_STATE_ACTIVE;
    const struct device *fdev = erase_fa ? flash_area_get_device(erase_fa) : NULL;

    /* Suspended before the write: the SPI NOR is runtime-resumed by this write */
    if (IS_ENABLED(CONFIG_PM_DEVICE) && fdev) {
        (void)pm_device_state_get(fdev, &pm_state);
    }
#endif
    uint32_t t0 = k_uptime_get_32();
    int err = STOCK_IO->wr(STOCK_IO, xfer, block, chunk);
    uint32_t dt = k_uptime_get_32() - t0;

    if (was_active && dt >= ERASE_WAIT_LOG_MS) {
        LOG_DBG("wr blk %u chunk @%ld waited %u ms for the bg erase", block->number,
                (long)chunk->offset, dt);
    }
#ifdef CONFIG_APP_DFU_ERASE_PACED
    /* Paced erase: one sector right after a successful chunk write, while the cursor has more.
     * Skipped while a sector is being erased, so two erases never run back to back.
     */
    if (err == 0 && erase_active && !erase_running && erase_next < erase_end) {
        k_work_reschedule_for_queue(ERASE_WQ, &erase_work, K_NO_WAIT);
    }
#endif
#ifdef CONFIG_APP_DFU_TIMING_LOG
    if (dt > 5U) {
        LOG_INF("wr blk %u chunk @%ld size %u: %u ms, nor %s, bg erase %s, err %d",
                block->number, (long)chunk->offset, (unsigned)chunk->size, dt,
                pm_state == PM_DEVICE_STATE_SUSPENDED ? "resumed" : "active",
                was_active ? "active" : "idle", err);
    }
#endif

    return err;
}

static int wrap_rd(const struct bt_mesh_blob_io *io, const struct bt_mesh_blob_xfer *xfer,
                   const struct bt_mesh_blob_block *block, const struct bt_mesh_blob_chunk *chunk)
{
    return STOCK_IO->rd(STOCK_IO, xfer, block, chunk);
}

#define DFU_IO (&blob_io_wrap)
#else
#define DFU_IO (&blob_io_fs->io)
#endif /* CONFIG_APP_DFU_PRE_ERASE */

__weak void dfu_target_xfer_active(bool active)
{
    ARG_UNUSED(active);
}

/**
 * @brief Read the MCUBoot v1 image header for the primary (running) image.
 *
 * This helper reads the MCUBoot v1 image header located at the beginning of
 * the primary image flash area (FLASH_AREA_ID(image_0)). The header contents
 * are copied into the provided @p img_header buffer.
 *
 * Note: The caller must provide a valid pointer to a mcuboot_img_header_v1
 * buffer. The function returns 0 on success or a negative errno value on
 * failure (for example, -EINVAL for a NULL pointer or the error returned by
 * flash_area_open/flash_area_read).
 *
 * @param[out] img_header Pointer to a mcuboot_img_header_v1 structure to be
 *                        filled with the header data.
 *
 * @return 0 on success, negative errno on error.
 */
static int get_current_mcuboot_img_header(struct mcuboot_img_header_v1 *img_header_v1)
{
    struct mcuboot_img_header img_header;
    int rc;

    if (img_header_v1 == NULL) {
        return -EINVAL;
    }

    rc = boot_read_bank_header(PARTITION_ID(slot0_partition), &img_header,
				    sizeof(img_header));
    if (rc) {
        return rc;
    }

    *img_header_v1 = img_header.h.v1;

    return rc;
}

/**
 * firmware_version_compare - Compare semantic firmware versions
 *
 * Compares the currently installed firmware version (mcuboot format) against an
 * incoming firmware version (mesh DFU metadata format) to determine update
 * ordering. Comparison is performed lexicographically in the order:
 *   1. major
 *   2. minor
 *   3. revision
 *   4. build_num
 *
 * Both structures use the same semantic versioning format (major.minor.revision+build_num),
 * so fields are compared one-to-one. All values are cast to uint32_t for each
 * comparison to avoid issues with signedness or platform-dependent integer widths.
 *
 * Parameters:
 * @current_version: Pointer to the currently installed firmware version in
 *                   mcuboot_img_sem_ver format. Must not be NULL.
 * @incoming_version: Pointer to the incoming firmware version in
 *                    bt_mesh_dfu_metadata_fw_ver format. Must not be NULL.
 *
 * Return:
 *  - -EINVAL if either @current_version or @incoming_version is NULL.
 *  -  1  if the incoming version is newer than the current version (i.e.,
 *         incoming > current).
 *  - -1  if the incoming version is older than the current version (i.e.,
 *         incoming < current).
 *  -  0  if all version fields (major, minor, revision, build_num) are equal.
 *
 * Notes:
 * - The function performs a strict lexicographical comparison and stops at the
 *   first differing field.
 * - Both mcuboot and Mesh DFU metadata use identical semantic versioning with
 *   major.minor.revision.build_num fields.
 */
static int firmware_version_compare(struct mcuboot_img_sem_ver *current_version,
                                    struct bt_mesh_dfu_metadata_fw_ver *incoming_version)
{
    if (current_version == NULL || incoming_version == NULL) {
        return -EINVAL;
    }

    /* Compare major */
    if ((uint32_t)current_version->major < (uint32_t)incoming_version->major) {
        return 1;
    } else if ((uint32_t)current_version->major > (uint32_t)incoming_version->major) {
        return -1;
    }

    /* Compare minor */
    if ((uint32_t)current_version->minor < (uint32_t)incoming_version->minor) {
        return 1;
    } else if ((uint32_t)current_version->minor > (uint32_t)incoming_version->minor) {
        return -1;
    }

    /* Compare revision */
    if ((uint32_t)current_version->revision < (uint32_t)incoming_version->revision) {
        return 1;
    } else if ((uint32_t)current_version->revision > (uint32_t)incoming_version->revision) {
        return -1;
    }

    /* Compare build_num */
    if ((uint32_t)current_version->build_num < (uint32_t)incoming_version->build_num) {
        return 1;
    } else if ((uint32_t)current_version->build_num > (uint32_t)incoming_version->build_num) {
        return -1;
    }

    /* All comparable fields equal */
    return 0;
}

static int dfu_srv_check(struct bt_mesh_dfu_srv *srv,
                         const struct bt_mesh_dfu_img *img,
                         struct net_buf_simple *metadata,
                         enum bt_mesh_dfu_effect *effect)
{
    struct mcuboot_img_header_v1 current_img_header;
    struct bt_mesh_dfu_metadata decoded_metadata;
    int rc;
    int version_cmp;

#ifdef CONFIG_BT_MESH_DFU_METADATA
    rc = bt_mesh_dfu_metadata_decode(metadata, &decoded_metadata);
    if (rc) {
        return rc;
    }

    printk("Decoded DFU metadata:\n");
    printk("  Firmware Version: major=%u, minor=%u, revision=%u, build_num=%u\n",
           decoded_metadata.fw_ver.major,
           decoded_metadata.fw_ver.minor,
           decoded_metadata.fw_ver.revision,
           decoded_metadata.fw_ver.build_num);
    printk("  Firmware Size: %u bytes\n", decoded_metadata.fw_size);

    rc = get_current_mcuboot_img_header(&current_img_header);
    if (rc) {
        return rc;
    }

    printk("Current firmware version: major=%u, minor=%u, revision=%u, build_num=%u\n",
           current_img_header.sem_ver.major,
           current_img_header.sem_ver.minor,
           current_img_header.sem_ver.revision,
           current_img_header.sem_ver.build_num);

    version_cmp = firmware_version_compare(&current_img_header.sem_ver,
                                        &decoded_metadata.fw_ver);
    if (version_cmp != 1) {
        /* Incoming version is not newer */
        printk("Incoming firmware version is not newer than current version\n");
        return -EINVAL;
    }

    /**
     * TODO: determine appropriate effect based on metadata and device state
     */
    *effect = BT_MESH_DFU_EFFECT_NONE;
#else
    *effect = BT_MESH_DFU_EFFECT_NONE;
#endif /* CONFIG_BT_MESH_DFU_METADATA */

    return 0;
}



static int dfu_srv_start(struct bt_mesh_dfu_srv *srv,
                         const struct bt_mesh_dfu_img *img,
                         struct net_buf_simple *metadata,
                         const struct bt_mesh_blob_io **io)
{
    /* Provide BLOB IO stream for receiving the firmware image */
    *io = DFU_IO;
#ifdef CONFIG_APP_DFU_PRE_ERASE
    erase_begin(metadata);
#endif

    dfu_target_xfer_active(true);

    return 0;
}

static void dfu_srv_end(struct bt_mesh_dfu_srv *srv,
                        const struct bt_mesh_dfu_img *img,
                        bool success)
{
    dfu_target_xfer_active(false);
#ifdef CONFIG_APP_DFU_PRE_ERASE
    erase_stop();
#endif

    if (success) {
        printk("DFU transfer completed successfully\n");
        bt_mesh_dfu_srv_verified(srv);
    } else {
        printk("DFU transfer failed\n");
    }
}

static int dfu_srv_apply(struct bt_mesh_dfu_srv *srv,
                         const struct bt_mesh_dfu_img *img)
{
    printk("Applying new firmware image\n");

    dfu_target_xfer_active(false);

    /* Request MCUBoot to upgrade the image on next reboot */
    boot_request_upgrade(BOOT_UPGRADE_PERMANENT);

    printk("Rebooting to apply new firmware...\n");
    sys_reboot(SYS_REBOOT_WARM);

    return 0;
}

static int dfu_srv_recover(struct bt_mesh_dfu_srv *srv,
                           const struct bt_mesh_dfu_img *img,
                           const struct bt_mesh_blob_io **io)
{
    printk("Recovering DFU transfer after reboot\n");

    /* Provide BLOB IO stream for resuming the firmware image transfer */
    *io = DFU_IO;

    dfu_target_xfer_active(true);

    return 0;
}

static const struct bt_mesh_dfu_srv_cb dfu_srv_cb = {
	.check = dfu_srv_check,
	.start = dfu_srv_start,
	.end = dfu_srv_end,
	.apply = dfu_srv_apply,
	.recover = dfu_srv_recover,
};

struct bt_mesh_dfu_srv dfu_srv = BT_MESH_DFU_SRV_INIT(&dfu_srv_cb, dfu_imgs, ARRAY_SIZE(dfu_imgs));

/**
 * Compute the length of the signed image in slot0 from its MCUboot header and
 * TLV areas. This equals the size of zephyr.signed.bin without padding.
 */
static int get_slot0_signed_size(uint32_t *size)
{
    const struct flash_area *fa;
    struct {
        uint32_t magic;
        uint32_t load_addr;
        uint16_t hdr_size;
        uint16_t protect_tlv_size;
        uint32_t img_size;
    } __packed hdr;
    struct {
        uint16_t magic;
        uint16_t tlv_tot;
    } __packed tlv;
    uint32_t off;
    int rc;

    rc = flash_area_open(PARTITION_ID(slot0_partition), &fa);
    if (rc) {
        return rc;
    }

    rc = flash_area_read(fa, 0, &hdr, sizeof(hdr));
    if (rc) {
        goto out;
    }

    off = hdr.hdr_size + hdr.img_size;

    if (hdr.protect_tlv_size) {
        rc = flash_area_read(fa, off, &tlv, sizeof(tlv));
        if (rc) {
            goto out;
        }
        if (tlv.magic != IMAGE_TLV_PROT_INFO_MAGIC) {
            rc = -EBADMSG;
            goto out;
        }
        off += hdr.protect_tlv_size;
    }

    rc = flash_area_read(fa, off, &tlv, sizeof(tlv));
    if (rc) {
        goto out;
    }
    if (tlv.magic != IMAGE_TLV_INFO_MAGIC) {
        rc = -EBADMSG;
        goto out;
    }

    *size = off + tlv.tlv_tot;
out:
    flash_area_close(fa);
    return rc;
}

static int fwid_fill(void)
{
    struct mcuboot_img_header_v1 hdr;
    uint32_t size = 0;
    int rc;

    rc = get_current_mcuboot_img_header(&hdr);
    if (rc) {
        return rc;
    }

    rc = get_slot0_signed_size(&size);
    if (rc) {
        return rc;
    }

    fwid[0] = FWID_CORE_TYPE_APP;
    fwid[1] = hdr.sem_ver.major;
    fwid[2] = hdr.sem_ver.minor;
    sys_put_le16(hdr.sem_ver.revision, &fwid[3]);
    sys_put_le32(hdr.sem_ver.build_num, &fwid[5]);
    fwid[9] = size & 0xff;
    fwid[10] = (size >> 8) & 0xff;
    fwid[11] = (size >> 16) & 0xff;

#if defined(CONFIG_LOG)
    LOG_INF("FWID %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x (size %u)",
            fwid[0], fwid[1], fwid[2], fwid[3], fwid[4], fwid[5], fwid[6],
            fwid[7], fwid[8], fwid[9], fwid[10], fwid[11], size);
#else
    /* Logging compiled out (LPN power build): still show the FWID at boot */
    printk("FWID %02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x (size %u)\n",
           fwid[0], fwid[1], fwid[2], fwid[3], fwid[4], fwid[5], fwid[6],
           fwid[7], fwid[8], fwid[9], fwid[10], fwid[11], size);
#endif

    return 0;
}

int dfu_target_init(struct bt_mesh_blob_io_flash *fs)
{
    int rc;

    blob_io_fs = fs;
#ifdef CONFIG_APP_DFU_PRE_ERASE
    k_work_init_delayable(&erase_work, erase_work_fn);
    rc = flash_area_open(fs->area_id, &erase_fa);
    if (rc) {
        printk("bg erase disabled, cannot open flash area (%d)\n", rc);
        erase_fa = NULL;
    } else {
        size_t area = erase_fa->fa_size;

        erase_limit = area > fs->offset ? ROUND_DOWN(area - fs->offset, ERASE_SECTOR) : 0;
#ifdef CONFIG_APP_DFU_ERASE_OWN_WQ
        /* Named, so it shows up in the thread analyzer output (needs CONFIG_THREAD_NAME) */
        const struct k_work_queue_config erase_wq_cfg = { .name = "dfu_erase_wq" };

        k_work_queue_init(&erase_wq);
        k_work_queue_start(&erase_wq, erase_wq_stack, K_THREAD_STACK_SIZEOF(erase_wq_stack),
                           CONFIG_APP_DFU_ERASE_WQ_PRIO, &erase_wq_cfg);
#endif
    }
    blob_io_wrap.open = wrap_open;
    blob_io_wrap.close = wrap_close;
    blob_io_wrap.block_start = wrap_block_start;
    blob_io_wrap.block_end = NULL; /* the stock flash IO has none */
    blob_io_wrap.wr = wrap_wr;
    blob_io_wrap.rd = wrap_rd;
#endif

    rc = fwid_fill();
    if (rc) {
        printk("Failed to build FWID: %d\n", rc);
    }

    return rc;
}

int dfu_target_confirm_image(void)
{
    int rc;

    rc = boot_write_img_confirmed();
    if (rc) {
        printk("Failed to confirm image: %d\n", rc);
    }

    bt_mesh_dfu_srv_applied(&dfu_srv);

    return rc;
}
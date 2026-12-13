.. _bluetooth_mesh_dfu_target_lpn:

Bluetooth: Mesh DFU Target LPN
###############################

Overview
********

This sample demonstrates a Bluetooth Mesh Device Firmware Update (DFU) Target
configured as a Low Power Node (LPN). It implements the Firmware Update Server Model,
and BLOB Transfer Server Model. The sample supports provisioning over both the
Advertising and the GATT Provisioning Bearers (i.e., PB-ADV and PB-GATT).

This device is designed for battery-powered applications where power consumption
must be minimized. As an LPN, it periodically sleeps and wakes to poll a Friend
node for buffered messages. The device can:

* Receive and apply firmware updates while operating as an LPN
* Send Generic OnOff messages via button press
* Operate with minimal power consumption

The LPN automatically seeks and establishes friendship with an available Friend
node (CONFIG_BT_MESH_LPN_AUTO=y).

Requirements
************

* LP_EM_CC2340R53 Launchpad
* At least one Friend node in the mesh network
  (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_target_friend`)
* DFU Distributor node for firmware updates
  (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_distributor_shell`)
* SimpleLink Connect Mobile App for provisioning

User Interface
**************

LEDs:
   Used to identify the device being provisioned.

Buttons (if available):
   Button presses toggle and send Generic OnOff messages to the configured
   group or publication address.

Terminal Emulator (optional):
   For development and debugging, enable serial output by setting:

   * CONFIG_LOG=y
   * CONFIG_CONSOLE=y
   * CONFIG_PRINTK=y
   * CONFIG_SERIAL=y

   Note: Enabling logging significantly increases power consumption.

Building and Running
********************

This sample can be found under
:zephyr_file:`samples/bluetooth/mesh_dfu_target_lpn` in the Zephyr tree.

See :ref:`bluetooth samples section <bluetooth-samples>` for details.

Build and flash the application as follows:

.. zephyr-app-commands::
   :zephyr-app: samples/bluetooth/mesh_dfu_target_lpn
   :board: <board>
   :goals: flash
   :compact:

Refer to your :ref:`board's documentation <boards>` for alternative
flash instructions if your board doesn't support the ``flash`` target.

Power Consumption
*****************

This sample is optimized for low power operation. For production deployment:

**Low Power Configuration (prj.conf):**

Disable logging and serial output:

* CONFIG_LOG=n
* CONFIG_CONSOLE=n
* CONFIG_PRINTK=n
* CONFIG_SERIAL=n
* CONFIG_BOOT_BANNER=n

**Development Configuration:**

For debugging, logging can be enabled, but this significantly increases power
consumption.

Provisioning
************

The device must be provisioned into a mesh network using the SimpleLink Connect
Mobile App. The app must provide an Application Key and bind it to the appropriate
models.

Refer to SimpleLinkConnectMeshGuide.rst for detailed provisioning instructions.

**Device Configuration:**

1. Provision the device into the mesh network
2. Add an Application Key
3. Bind the Application Key to:

   * Firmware Update Server Model
   * BLOB Transfer Server Model

4. Verify the device establishes friendship with a Friend node

After provisioning, monitor serial output (if enabled) for "LPN established"
messages indicating successful friendship establishment.

Usage Scenarios
***************

Scenario 1: LPN Operation with Friend Node
===========================================

This is the primary operational mode for this device.

**Setup:**

* 1 or more LPN Target nodes (this sample)
* At least 1 Friend node (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_target_friend`)
* Provisioner device

**Operation:**

1. After provisioning, the LPN automatically seeks a Friend node
2. When a Friend responds, friendship is established
3. The LPN enters low power mode, sleeping between poll intervals
4. The LPN wakes periodically to poll the Friend for buffered messages
5. Messages from other nodes are buffered by the Friend and delivered during polls

**Observing Operation:**

If serial output is enabled, you will see:

* "LPN established: net_idx=0xXXXX, friend_addr=0xXXXX, queue_size=XX, recv_win=XX"
* "LPN polled: net_idx=0xXXXX, friend_addr=0xXXXX, retry=true/false"
* Periodic poll messages indicating the LPN is operating normally

Scenario 2: Receiving Firmware Updates as LPN
==============================================

This scenario demonstrates how the LPN receives and applies firmware updates
while maintaining low power operation.

**Setup:**

* 1 DFU Distributor node
* 1 Friend node (separate from Distributor)
* 1 LPN Target node (this sample)

**Important:** The Friend node must be a separate device from the Distributor.

**Operation:**

1. Ensure the LPN has established friendship with a Friend node
2. The DFU Distributor initiates firmware distribution using BLOB Pull Mode to the
   LPN's unicast address
3. Firmware chunks are sent to the LPN via the mesh network
4. The Friend node buffers these messages for the LPN
5. The LPN wakes periodically to poll and receives firmware chunks incrementally
6. The LPN stores firmware to flash as chunks arrive
7. After receiving all chunks, the LPN verifies the firmware
8. The LPN prints "DFU transfer completed successfully"
9. The LPN automatically resets itself
10. MCUboot copies firmware from secondary to primary slot and boots into new firmware
11. After boot, the LPN confirms the new image and re-establishes friendship

**Timing Considerations:**

* LPN firmware updates take significantly longer than non-LPN updates
* Duration depends on:

  * Firmware image size
  * LPN poll interval (CONFIG_BT_MESH_LPN_POLL_TIMEOUT)
  * Friend queue size and receive window
  * Segmentation settings between Distributor, Friend, and LPN
  * Network conditions

**Monitoring:**

**Tip:** Monitor the **LPN Target terminal** for real-time DFU progress.
The LPN Target prints detailed information for each received chunk during wake periods.

If serial output is enabled, you will see:

* "LPN established: net_idx=0xXXXX, friend_addr=0xXXXX, queue_size=XX, recv_win=XX"
* "LPN polled: net_idx=0xXXXX, friend_addr=0xXXXX, retry=true/false"
* Block status messages
* "DFU transfer completed successfully"
* Device automatically reboots
* MCUboot upgrade messages:

  .. code-block:: text

     I: Image 0 upgrade secondary slot -> primary slot
     I: Erasing the primary slot
     I: Image 0 copying the secondary slot to the primary slot: 0x41560 bytes
     I: Bootloader chainload address offset: 0xa000
     I: Jumping to the first image slot

* Device boots into new firmware
* "LPN established..." (friendship re-established)

LPN Configuration
*****************

Key configuration parameters in prj.conf:

**LPN Settings:**

* **CONFIG_BT_MESH_LOW_POWER=y:** Enables Low Power Node feature
* **CONFIG_BT_MESH_LPN_AUTO=y:** Automatically seeks friendship on startup
* **CONFIG_BT_MESH_LPN_POLL_TIMEOUT=80:** Poll timeout in 100ms units (8 seconds)
* **CONFIG_BT_MESH_LPN_INIT_POLL_TIMEOUT=80:** Initial poll timeout
* **CONFIG_BT_MESH_LPN_SCAN_LATENCY=2:** Scan latency after waking

**Segmentation Settings (for DFU):**

* **CONFIG_BT_MESH_TX_SEG_MAX=10:** Maximum outgoing segments
* **CONFIG_BT_MESH_RX_SEG_MAX=10:** Maximum incoming segments
* **CONFIG_BT_MESH_TX_SEG_MSG_COUNT=1:** Segmented message buffers (TX)
* **CONFIG_BT_MESH_RX_SEG_MSG_COUNT=1:** Segmented message buffers (RX)

These values balance power consumption with reliable firmware transfer.

**Adjusting Poll Interval:**

To change how frequently the LPN wakes:

* Decrease CONFIG_BT_MESH_LPN_POLL_TIMEOUT for faster response (higher power)
* Increase for longer sleep periods (lower power, slower DFU)

DFU Process Details
*******************

When this LPN receives a firmware update:

1. **Friend Buffering:** Distributor sends firmware chunks using BLOB Pull Mode;
   Friend buffers them
2. **LPN Polling:** LPN wakes and polls Friend for messages
3. **Chunk Reception:** LPN receives buffered firmware chunks during polls
4. **Incremental Storage:** Each chunk is written to flash slot1_partition
5. **Verification:** After all chunks received, firmware is verified
6. **Completion:** LPN prints "DFU transfer completed successfully"
7. **Automatic Reset:** LPN automatically resets itself
8. **MCUboot Upgrade:** MCUboot copies firmware from secondary slot to primary slot:

   .. code-block:: text

      I: Image 0 upgrade secondary slot -> primary slot
      I: Erasing the primary slot
      I: Image 0 copying the secondary slot to the primary slot: 0x41560 bytes
      I: Bootloader chainload address offset: 0xa000
      I: Jumping to the first image slot

9. **Boot:** Device boots into new firmware
10. **Confirmation:** New firmware confirms image to MCUboot
11. **Re-establishment:** LPN re-establishes friendship with Friend node

The entire process is automatic and optimized for low power operation.

Troubleshooting
***************

**Friendship Issues:**

* If LPN cannot establish friendship:

  * Verify at least one Friend node is present and provisioned
  * Check Friend node has CONFIG_BT_MESH_FRIEND=y
  * Ensure Friend and LPN are on the same subnet
  * Check Friend queue size is sufficient (CONFIG_BT_MESH_FRIEND_QUEUE_SIZE)

* If friendship terminates frequently:

  * Increase Friend receive window (CONFIG_BT_MESH_FRIEND_RECV_WIN)
  * Adjust LPN poll timeout (CONFIG_BT_MESH_LPN_POLL_TIMEOUT)
  * Check for network interference or range issues

**DFU Issues:**

* If DFU times out or fails:

  * Verify friendship is stable before starting DFU
  * Ensure Friend queue size can accommodate firmware chunks
  * Consider temporarily increasing LPN poll rate
  * Check MCUboot and flash partition configuration
  * Monitor serial output (if enabled) for error messages

* If DFU is too slow:

  * Decrease LPN poll timeout for more frequent polling
  * Ensure Friend receive window is adequate
  * Check network conditions and node proximity

**Power Consumption Issues:**

* If power consumption is higher than expected:

  * Disable all logging (CONFIG_LOG=n)
  * Disable serial/console (CONFIG_CONSOLE=n, CONFIG_SERIAL=n)
  * Increase poll timeout for longer sleep periods
  * Check for LED activity and disable if not needed

**General Issues:**

* Verify all nodes are provisioned on the same network
* Check Application Key bindings on all required models
* Ensure MCUboot is properly configured
* Monitor all device serial outputs for error messages (if logging enabled)

.. _bluetooth_mesh_dfu_target_friend:

Bluetooth: Mesh DFU Target with Friend
#######################################

Overview
********

This sample demonstrates a Bluetooth Mesh Device Firmware Update (DFU) Target
node with Friend capability. It implements the Firmware Update Server Model and
BLOB Transfer Server Model, along with standard mesh models. The sample supports
provisioning over both the Advertising and the GATT Provisioning Bearers (i.e.,
PB-ADV and PB-GATT).

This device serves two primary roles:

1. **DFU Target:** Can receive and apply firmware updates distributed by a
   DFU Distributor node
2. **Friend Node:** Can establish friendships with Low Power Nodes (LPNs) and
   buffer messages for them

The Friend capability makes this sample suitable for use in mesh networks with
LPN devices, where it can act as a message relay and buffer for sleeping LPN nodes.

Requirements
************

* LP_EM_CC2340R53 Launchpad
* Terminal emulator (e.g., PuTTY or Tera Term)
* DFU Distributor node (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_distributor_shell`)
* SimpleLink Connect Mobile App

User Interface
**************

LEDs:
   Used to identify the device being provisioned.

Building and Running
********************

This sample can be found under
:zephyr_file:`samples/bluetooth/mesh_dfu_target_friend` in the Zephyr tree.

See :ref:`bluetooth samples section <bluetooth-samples>` for details.

Build and flash the application as follows:

.. zephyr-app-commands::
   :zephyr-app: samples/bluetooth/mesh_dfu_target_friend
   :board: <board>
   :goals: flash
   :compact:

Refer to your :ref:`board's documentation <boards>` for alternative
flash instructions if your board doesn't support the ``flash`` target.

Provisioning
************

The device must be provisioned into a mesh network using the SimpleLink Connect
Mobile App. The app must provide an Application Key and bind it to the Firmware
Update Server and BLOB Transfer Server models.

Refer to SimpleLinkConnectMeshGuide.rst for detailed provisioning instructions.

**Device Configuration:**

1. Provision the device into the mesh network
2. Add an Application Key
3. Bind the Application Key to:

   * Firmware Update Server Model
   * BLOB Transfer Server Model

The device is now ready to:

* Receive firmware updates from a DFU Distributor
* Establish friendships with LPN nodes (automatic)

CC2340R53 build (reduced configuration)
***************************************

``prj.conf`` is tuned for CC2745R10. The CC2340R53 has 64 KB RAM and a
228 KiB image slot, so ``boards/lp_em_cc2340r53.conf`` is merged on top of
``prj.conf`` for that board only. It removes the shell (mesh, kernel), the
thread analyzer, stack canaries, thread names and all logging, turns off the
BLOB client and shrinks the HCI event buffer counts. ``printk`` output stays.

To get the full configuration back, build for the CC2745R10 board (the file
is ignored), or delete ``boards/lp_em_cc2340r53.conf``. ``debug.conf`` does
not fit on the CC2340R53; use it with the CC2745R10.

Usage Scenarios
***************

This device can be used in multiple scenarios:

Scenario 1: As a DFU Target (Non-LPN)
======================================

In this scenario, the device receives firmware updates directly from a DFU
Distributor node.

**Setup:**

* 1 DFU Distributor node
* 1 or more DFU Target nodes (this sample)

**Operation:**

1. Ensure the device is provisioned and configured (see Provisioning section)
2. The DFU Distributor will initiate firmware distribution
3. Monitor the serial output for DFU progress:

   * Receiving firmware chunks with detailed chunk information
   * Block status messages
   * "DFU transfer completed successfully"
   * Device automatically resets itself
   * MCUboot copies firmware from secondary to primary slot:

     .. code-block:: text

        I: Image 0 upgrade secondary slot -> primary slot
        I: Erasing the primary slot
        I: Image 0 copying the secondary slot to the primary slot: 0x41560 bytes
        I: Bootloader chainload address offset: 0xa000
        I: Jumping to the first image slot

   * Device boots into new firmware
   * "Image confirmed"

4. The device is now running the new firmware version

Scenario 2: As a Friend Node for LPN DFU
=========================================

In this scenario, the device acts as a Friend node, establishing a friendship
with an LPN and buffering messages during LPN DFU operations.

**Setup:**

* 1 DFU Distributor node (separate device)
* 1 Friend node (this sample)
* 1 or more LPN Target nodes (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_target_lpn`)

**Operation:**

1. Ensure all devices are provisioned and configured
2. The Friend node will automatically establish friendship when an LPN requests it
3. Monitor the serial output for Friend activity
4. During LPN DFU:

   * The Distributor initiates firmware distribution
   * The Distributor sends firmware chunks to the LPN's unicast address
   * This Friend node relays and buffers messages for the LPN
   * The LPN wakes periodically to poll and retrieve buffered messages
   * Firmware chunks are delivered incrementally to the LPN
   * **Important:** LPN firmware distribution takes significantly longer than
     non-LPN distribution due to sleep cycles.

Troubleshooting
***************

**DFU Issues:**

* If DFU fails, check serial output for error messages
* Verify the device is properly provisioned and models are bound
* Ensure sufficient flash space for firmware image
* Check MCUboot configuration

**Friend Issues:**

* If LPNs fail to establish friendship, verify:

  * Friend feature is enabled (CONFIG_BT_MESH_FRIEND=y)
  * Friend queue size is sufficient
  * No conflicts with other Friend nodes

* Monitor serial output for Friend establishment messages

**General Issues:**

* Verify all nodes are on the same mesh network
* Check Application Key bindings all use the same Application Key
* Ensure proper mesh network configuration

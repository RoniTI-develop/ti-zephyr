.. _bluetooth_mesh_dfu_distributor_shell:

Bluetooth: Mesh DFU Distributor Shell
######################################

Overview
********

This sample demonstrates a Bluetooth Mesh Device Firmware Update (DFU) Distributor
with shell interface. It implements the Firmware Distribution Server Model, Firmware
Update Client Model, BLOB Transfer Client Model, and BLOB Transfer Server Model.
The sample supports provisioning over both the Advertising and the GATT Provisioning
Bearers (i.e., PB-ADV and PB-GATT).

The DFU Distributor is responsible for distributing firmware images to one or more
Target nodes in a mesh network. It receives firmware images (stored in flash) via
the SMP Service and uses the Firmware Distribution and BLOB Transfer models to send
them to Target nodes.

Requirements
************

To demonstrate both non-LPN and LPN firmware distribution scenarios, you need:

* 3x LP_EM_CC2340R53 launchpad boards:

  * 1x Distributor node (this sample)
  * 1x Target node (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_target_friend`)
  * 1x LPN Target node (e.g., :zephyr_file:`samples/bluetooth/mesh_dfu_target_lpn`)

* Terminal emulator for each device (e.g., PuTTY or Tera Term)
* Signed firmware images to distribute to targets
* SimpleLink Connect Mobile App for:

  * Provisioning all mesh nodes
  * Uploading firmware images to the Distributor via SMP Service

**Note:** The Target node can serve dual roles as both a non-LPN Target and Friend node
for the LPN Target, enabling demonstration of both scenarios with 3 devices.

User Interface
**************

LEDs:
   Used to identify the device being provisioned.

Terminal Emulator:
   Used to interact with the mesh shell and issue DFU commands.

Building and Running
********************

This sample can be found under
:zephyr_file:`samples/bluetooth/mesh_dfu_distributor_shell` in the Zephyr tree.

See :ref:`bluetooth samples section <bluetooth-samples>` for details.

Build and flash the application as follows:

.. zephyr-app-commands::
   :zephyr-app: samples/bluetooth/mesh_dfu_distributor_shell
   :board: <board>
   :goals: flash
   :compact:

Refer to your :ref:`board's documentation <boards>` for alternative
flash instructions if your board doesn't support the ``flash`` target.

Note: This sample requires MCUboot bootloader support. The firmware images
to be distributed must be signed MCUboot images.

Provisioning
************

The Distributor must be provisioned into a mesh network using the SimpleLink
Connect Mobile App. The app must provide an Application Key and bind it to the
Firmware Distribution Server Model, Firmware Update Client Model, BLOB Transfer
Client Model, and BLOB Transfer Server Model.

Refer to SimpleLinkConnectMeshGuide.rst for detailed provisioning instructions.

**Distributor Configuration:**

1. Provision the device into the mesh network
2. Add an Application Key
3. Bind the Application Key to:

   * Firmware Distribution Server Model
   * Firmware Update Client Model
   * BLOB Transfer Client Model
   * BLOB Transfer Server Model

Testing
*******

After provisioning the Distributor and Target nodes, you can perform firmware
distribution. Two common scenarios are described below.

For complete details on DFU shell commands, refer to the
`Bluetooth Mesh Shell documentation
<https://docs.zephyrproject.org/latest/connectivity/bluetooth/api/mesh/shell.html>`_.

Prerequisites
=============

Before starting a DFU procedure:

1. Ensure all nodes (Distributor and Targets) are provisioned and configured
2. Upload the signed firmware image to the Distributor's flash partition
   (slot1_partition) using the SimpleLink Connect Mobile App via SMP Service
3. Know the unicast addresses of your Target node(s)
4. Have serial terminals open for all relevant devices

**Note:** When uploading firmware via SMP, use "Upload only" mode to prevent
MCUboot from upgrading the Distributor's running image. The uploaded image will
be stored in external flash for distribution to Target nodes.

Erasing the uploaded image
==========================

To remove the image uploaded over SMP and forget the mesh DFU slots that pointed at it:

.. code-block:: bash

   dfud erase

Only the image extent is erased. Use ``dfud erase all`` to erase the whole ``slot1_partition``.
The command is refused while a distribution or an upload is running. The same image can also be
erased from the provisioner with ``dfup smp-erase``
(:zephyr_file:`samples/bluetooth/mesh_dfu_provisioner_shell`), but that erases the whole slot and
does not clear the mesh DFU slots.

Scenario 1: DFU to a Single Non-LPN Device
===========================================

This scenario demonstrates firmware distribution to a regular (non-Low Power Node)
Target device, such as a device running the
:zephyr_file:`samples/bluetooth/mesh_dfu_target_friend` sample.

**Network Topology:**

* 1 Distributor node (this sample)
* 1 Target node (non-LPN, e.g., mesh_dfu_target_friend)

**On the Target Device:**

The Target device must be provisioned and configured with:

* Application Key bound to Firmware Update Server Model
* Application Key bound to BLOB Transfer Server Model

The Target will automatically receive and process firmware updates when initiated
by the Distributor.

**On the Distributor Device:**

1. Initialize the mesh

   .. code-block:: bash

      mesh init

2. Add a firmware slot (this assumes firmware is pre-loaded in flash)

   .. code-block:: bash

      mesh models dfu slot add <image_size_in_bytes> <firmware_id> <metadata>

   Use the `zephyr/scripts/bluetooth/mesh/mesh_dfu_tools/mesh_dfu_fw_archive_generator.py`
   script to generate the firmware ID and metadata for the upgrade image. This will provide
   the firmware_id and metadata values to use in the above command.

3. Add the Target node as a receiver

   .. code-block:: bash

      mesh models dfd receivers-add <target_addr>,0

   Replace ``<target_addr>`` with the Target's unicast address (e.g., ``0x0004``).

4. Start the firmware distribution (BLOB Push Mode)

   .. code-block:: bash

      mesh models dfd start 0 0 0x0000 true 0xff 10 1

   The last parameter ``1`` specifies BLOB push mode for non-LPN devices.
   For LPN devices, use ``2`` to specify BLOB pull mode (see Scenario 2).

5. Monitor progress

   **Tip:** Monitor the **Target terminal** for real-time DFU progress. The Target
   prints detailed information for each received chunk, including chunk numbers and block status.

   **Distributor Shell:**

   * Does not automatically display progress
   * To check progress manually, type: ``mesh models dfu cli progress``
   * Shows progress percentage

   The distribution will proceed through these phases:

   * BLOB Transfer: Sending firmware chunks to Target
   * Verification: Target verifies received firmware
   * Application: Target applies the update and automatically reboots

**On the Target Device:**

The Target will:

1. Receive the firmware via BLOB Transfer
2. Store it to flash (slot1_partition)
3. Verify the firmware image
4. Print "DFU transfer completed successfully"
5. Automatically reset itself
6. MCUboot copies the firmware from secondary to primary slot
7. Boot into the new firmware
8. Confirm the new image

Monitor the Target's serial output for DFU status messages. After "DFU transfer completed
successfully" appears, you will see MCUboot messages showing the firmware upgrade process.

Scenario 2: DFU to a Single LPN Device
=======================================

This scenario demonstrates firmware distribution to a Low Power Node (LPN) Target
device, such as a device running the
:zephyr_file:`samples/bluetooth/mesh_dfu_target_lpn` sample. LPNs periodically
sleep to conserve power, so a Friend node is required to buffer messages.

**Network Topology:**

* 1 Distributor node (this sample)
* 1 Friend node (separate from Distributor, e.g., mesh_dfu_target_friend)
* 1 LPN Target node (mesh_dfu_target_lpn)

**Important:** The Friend node must be a separate device from the Distributor.
A device running :zephyr_file:`samples/bluetooth/mesh_dfu_target_friend` with
Friend feature enabled can serve this role.

**On the Friend Node:**

The Friend node must be:

* Provisioned into the mesh network
* Configured with Friend feature enabled (CONFIG_BT_MESH_FRIEND=y)
* Active and ready to establish friendship

The Friend node will automatically establish a friendship with the LPN when
requested.

**On the LPN Target Device:**

The LPN Target must be:

* Provisioned into the mesh network
* Application Key bound to Firmware Update Server Model
* Application Key bound to BLOB Transfer Server Model
* Configured as LPN (CONFIG_BT_MESH_LOW_POWER=y)
* Friendship established with a Friend node

Verify friendship is established by checking the LPN's serial output for
"LPN established" messages.

**On the Distributor Device:**

1. Initialize the mesh

   .. code-block:: bash

      mesh init

2. Add a firmware slot

   .. code-block:: bash

      mesh models dfu slot add <image_size_in_bytes> <firmware_id> <metadata>

   Use the `zephyr/scripts/bluetooth/mesh/mesh_dfu_tools/mesh_dfu_fw_archive_generator.py`
   script to generate the firmware ID and metadata for the upgrade image. This will provide
   the firmware_id and metadata values to use in the above command.
   Note the returned slot index (typically 0).

3. Add the LPN Target node as a receiver

   .. code-block:: bash

      mesh models dfd receivers-add <lpn_addr>,0

   Replace ``<lpn_addr>`` with the LPN Target's unicast address (e.g., ``0x0005``).

4. Start the firmware distribution (BLOB Pull Mode)

   .. code-block:: bash

      mesh models dfd start 0 0 0x0000 true 0xff 10 2

   The last parameter ``2`` specifies BLOB pull mode for LPN devices.

5. Monitor progress

   **IMPORTANT:** LPN firmware distribution takes significantly longer than
   non-LPN distribution due to the LPN's sleep cycles.

   **Tip:** Monitor the **LPN Target terminal** for real-time DFU progress. The LPN Target
   prints detailed information for each received chunk during wake periods.

   **Distributor Shell:**

   * Does not automatically display progress
   * To check progress manually, type: ``mesh models dfu cli progress``
   * Shows progress percentage

   The LPN wakes periodically to poll its Friend node, and firmware chunks are delivered
   during wake periods. Monitor the Distributor, Friend, and LPN serial outputs for progress.

**On the LPN Target Device:**

The LPN will:

1. Wake periodically according to its poll interval
2. Retrieve buffered messages from its Friend node
3. Receive firmware chunks incrementally
4. Store firmware to flash as chunks arrive
5. Verify the complete firmware image
6. Apply the update and reboot
7. Boot into the new firmware
8. Confirm the new image

Monitor the LPN's serial output during wake periods for DFU status.

Troubleshooting
===============

**General Issues:**

* Verify all nodes are properly provisioned and configured
* Ensure Application Keys are correctly bound to required models
* Check that firmware image is valid and pre-loaded in Distributor's flash
* Monitor all serial outputs for error messages

**LPN-Specific Issues:**

* If transfer times out: Verify LPN-Friend relationship is stable
* Ensure Friend node has sufficient queue size (CONFIG_BT_MESH_FRIEND_QUEUE_SIZE)
* Check Friend node receive window (CONFIG_BT_MESH_FRIEND_RECV_WIN)
* Verify LPN poll timeout configuration is appropriate

.. _bluetooth_mesh_dfu_provisioner_shell:

Bluetooth: Mesh DFU Provisioner Shell
#####################################

Overview
********

This sample replaces the phone (SimpleLink Connect app) in the Mesh DFU setup. It does the two
things the phone does today, from a shell:

1. **Builds the mesh network**: creates the network, provisions nodes and configures them
   (app keys, model binding, publish/subscribe) with the stock ``mesh`` shell commands.
2. **Uploads the signed firmware image to the Distributor** over MCUmgr SMP on BLE GATT, in
   "upload only" mode. The image lands in the Distributor's ``slot1_partition``.

The Distributor then distributes the image to the target nodes exactly as before, with its own
shell commands (``mesh models dfu slot add``, ``mesh models dfd receivers-add``,
``mesh models dfd start``). :zephyr_file:`samples/bluetooth/mesh_dfu_distributor_shell` is not
changed.

Zephyr only provides the peripheral side of the MCUmgr Bluetooth transport. ``src/smp_gatt_client.c``
adds the central side (scan, connect, discover the SMP characteristic, subscribe) and plugs it into
Zephyr's ``smp_client`` and ``img_mgmt_client``.

Requirements
************

* 1x LP-EM-CC2745R10-Q1 running this sample (the provisioner)
* 1x board running :zephyr_file:`samples/bluetooth/mesh_dfu_distributor_shell`
* 1x or more target nodes, for example :zephyr_file:`samples/bluetooth/mesh_dfu_target_friend`
* MCUboot built for the board, and a signed image to distribute
* ``mcumgr`` on the host, to load the image into the provisioner

Building
********

Use the helper script, which builds, signs and combines with MCUboot:

.. code-block:: console

   ti_tools/ble/ble_mesh_dfu/build_mesh_dfu_samples.sh -s mcuboot -s provisioner

The result is
``build_mesh_dfu_provisioner_shell/zephyr/mesh_dfu_provisioner_shell_combined.hex``.

Or build only the application:

.. code-block:: console

   west build -p -b lp_em_cc2745r10_q1/cc2745r10_q1 \
       zephyr/samples/bluetooth/mesh_dfu_provisioner_shell -S ti-spi-nor-secondary-app

Shell commands
**************

Stock mesh commands, plus the ``dfup`` group added by this sample:

.. list-table::
   :header-rows: 1

   * - Command
     - What it does
   * - ``dfup net-init [netkey] [appkey]``
     - Sample command, not a Zephyr one. Creates the CDB with NetKey 0 and app key 0 (random, or the 32 hex character keys you give),
       provisions this board as node 0x0001 and adds the app key to it. Same as ``mesh cdb create``,
       ``mesh cdb app-key-add 0 0``, ``mesh prov local 0 0x0001`` and
       ``mesh models cfg appkey add 0 0``. Does not bind any models. Run ``mesh reset`` to start over
   * - ``dfup prov-scan [seconds]``
     - List unprovisioned PB-GATT devices with index, address, RSSI, UUID and name
   * - ``dfup prov-gatt <index> <addr>``
     - Provision a device from ``prov-scan`` over PB-GATT at the given unicast address
   * - ``dfup smp-scan [seconds] [name]``
     - List connectable devices (index, address, RSSI, name). Default 5 s. With ``name`` only
       devices whose name contains it are kept, which helps when the 16-entry list fills up
   * - ``dfup smp-connect <index>``
     - Connect to a device from ``smp-scan`` and find its SMP service
   * - ``dfup smp-upload [image]``
     - Upload the image stored in slot1 to the connected device (default image 0)
   * - ``dfup smp-list``
     - List the images on the connected device
   * - ``dfup erase [all]``
     - Erase the image uploaded into this board's own slot1. Without ``all`` only the image
       extent is erased
   * - ``dfup smp-erase``
     - Erase slot 1 on the connected Distributor over SMP. Always the whole slot, and the
       Distributor's mesh DFU slot entries are not cleared (run ``dfud erase`` there)
   * - ``dfup smp-disconnect``
     - Disconnect

Scanning and the SMP connection pause the mesh stack. It is resumed on disconnect.

Usage
*****

Load the image into the provisioner
===================================

The provisioner keeps the image in its own ``slot1_partition`` (external flash with the
``ti-spi-nor-secondary-app`` snippet). Load it over the UART with MCUmgr, in upload-only mode so
the provisioner does not swap to it:

.. code-block:: console

   mcumgr --conntype serial --connstring "dev=/dev/ttyACM0,baud=115200" image upload app_signed.bin

In WSL, attach the board's serial port first. In an administrator PowerShell on Windows:

.. code-block:: console

   usbipd list
   usbipd attach --wsl --busid <BUSID>

On Windows you can run ``mcumgr.exe`` against ``COMx`` instead, without usbipd.

Build the network
=================

The sample runs ``mesh init`` by itself at boot, so the mesh shell prints provisioning events.

.. code-block:: console

   dfup net-init
   dfup prov-scan 8
   dfup prov-gatt <Idx> <addr>
   mesh cdb show

For a device whose UUID you already know, ``mesh prov remote-gatt <uuid> 0 <addr> 0`` provisions it
directly. Use ``mesh prov beacon-listen on`` and ``mesh prov remote-adv <uuid> 0 <addr> 0`` for
PB-ADV devices.

Then configure each node as the phone guide does: add the app key, bind it to the models, and set
publish and subscribe addresses (``mesh models cfg ...``). The Distributor needs the app key bound
to the Firmware Distribution Server, Firmware Update Client, BLOB Transfer Client and BLOB Transfer
Server models.

Upload the image to the Distributor
===================================

.. code-block:: console

   dfup smp-scan 8
   dfup smp-connect <index of the Distributor>
   dfup smp-upload
   dfup smp-list
   dfup smp-disconnect

Pick the Distributor by name (``Zephyr BLE Mesh DFU Distributor Shell``) or address.

Distribute to the targets
=========================

On the Distributor shell, continue as in the distributor sample README:

.. code-block:: console

   mesh models dfu slot add <size> <firmware_id> <metadata>
   mesh models dfd receivers-add <target_addr>,0
   mesh models dfd start 0 0 0x0000 true 0xff 10 1

Limitations
***********

* The SMP characteristic is used without pairing. This matches the Distributor, which is built
  without ``BT_SMP``. If the Distributor enables authentication, this sample needs pairing support.
* ``BT_MESH_GATT_PROXY`` is enabled only because Zephyr 3.7's proxy client needs the identity key
  it provides. The proxy feature stays off at boot (``BT_MESH_GATT_PROXY_ENABLED=n``).
* Only one SMP connection is supported at a time.

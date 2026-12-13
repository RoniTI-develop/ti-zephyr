# BLE Mesh DFU Firmware Archive Generator

A Python script to create Bluetooth SIG compliant firmware archive files (.tar.gz) for BLE Mesh Device Firmware Update (DFU).

## Overview

This script automates the creation of firmware archives for BLE Mesh DFU by:
- Extracting metadata from Zephyr build artifacts
- Parsing Kconfig settings (.config file)
- Building composition data and computing AES-CMAC hash
- Encoding metadata in the correct binary format
- Packaging firmware with metadata according to the Mesh DFU specification

## Requirements

### Required (Standard Library)
- Python 3.6+
- Standard library modules: struct, tarfile, json, argparse, logging, re, os, sys, zlib

### Recommended (Optional)
```bash
pip install -r requirements.txt
```

- **cryptography**: For proper AES-CMAC composition hash (falls back to CRC32 placeholder if not available)
- **intelhex**: For converting Intel HEX to binary (falls back to objcopy if not available)
- **pyelftools**: For ELF parsing (currently uses defaults if not available)

## Usage

### Basic Usage

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend
```

This creates `mesh_dfu_firmware.tar.gz` with firmware and metadata extracted from the build directory.

### Specify Output Path

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend \
    -o firmware_v1.0.0.tar.gz
```

### Use Custom AES Key

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend \
    --key 00112233445566778899AABBCCDDEEFF
```

**Note**: If no key is provided, a zero key (16 bytes of zeros) is used by default.

### Verbose Output

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend -v
```

Shows detailed extraction information including hex dumps of binary data.

### Validation Only

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend --validate-only
```

Validates build artifacts and extracts metadata without creating the archive.

### Custom Firmware File

```bash
python3 mesh_dfu_fw_archive_generator.py build_mesh_dfu_target_friend \
    --firmware path/to/custom_firmware.bin
```

By default, the script uses `zephyr/zephyr.signed.hex` from the build directory.

## Output

The script creates a gzip-compressed tar archive (.tar.gz) containing:

1. **manifest.json** - JSON manifest with firmware metadata
2. **firmware.bin** - Binary firmware image
3. **metadata.bin** - DFU metadata in binary format
4. **metadata.json** - DFU metadata in JSON format (human-readable)

## Metadata Format

The script extracts the following metadata from build files:

### From .config (Kconfig)
- **Company ID** (CONFIG_BT_COMPANY_ID)
- **CRPL** - Replay Protection List size (CONFIG_BT_MESH_CRPL)
- **Features** - Relay, Proxy, Friend, Low Power flags
- **Version** - Firmware version (CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION)

### From ELF/Build
- **Composition Data** - Elements, models, and composition structure
- **Firmware Size** - Size of the firmware binary

### Computed
- **Composition Hash** - AES-CMAC hash of composition data page 0

## Binary Metadata Format

The metadata.bin file follows this format (little-endian):

```
Bytes  | Field          | Type    | Notes
-------|----------------|---------|-------
0      | major          | u8      |
1      | minor          | u8      |
2-3    | revision       | le16    |
4-7    | build_num      | le32    |
8-10   | fw_size        | le24    | 3 bytes!
11     | fw_core_type   | u8      | 0x01 = APP
12-15  | comp_hash      | le32    | Only if fw_core_type & 0x01
16-17  | elem_count     | le16    | Only if fw_core_type & 0x01
18+    | user_data      | bytes   | Optional
```

## Manifest Format

The manifest.json follows the Bluetooth SIG schema:

```json
{
    "manifest": {
        "firmware": {
            "firmware_image_file": "firmware.bin",
            "metadata_file": "metadata.bin",
            "firmware_id": "0102000000000000001CF304"
        }
    }
}
```

The `firmware_id` is a Base16 (hex) encoding of **12 bytes**:

| Bytes | Field         | Type   | Notes                                              |
|-------|---------------|--------|----------------------------------------------------|
| 0     | fw_core_type  | u8     | 0x01 = application core                            |
| 1     | major         | u8     |                                                    |
| 2     | minor         | u8     |                                                    |
| 3-4   | revision      | le16   |                                                    |
| 5-8   | build_num     | le32   |                                                    |
| 9-11  | fw_size       | le24   | Length in bytes of the firmware file given to the generator (use `zephyr.signed.bin`) |

Example: `0102000000000000001CF304` = core 1, version 2.0.0+0, size 0x04F31C.

The Distributor stores this value in the slot (`mesh models dfu slot add`) and, after
apply, compares it with the FWIDs reported by the Target (Firmware Update Info Status).
The Target (`mesh_dfu_common/src/dfu_target.c`) builds the same 12 bytes from the running
MCUboot image header and TLVs, so the two match only when the archive was generated from
the signed image.

## Metadata JSON Format

The metadata.json provides a human-readable version of metadata.bin:

```json
{
  "firmware_id": "0102000000000000001CF304",
  "metadata_hex": "02000000000000001CF30401A0C962B20100",
  "firmware_version": {
    "major": 2,
    "minor": 0,
    "revision": 0,
    "build_num": 0,
    "string": "2.0.0+0"
  },
  "firmware_size": 324380,
  "firmware_size_hex": "0x4F31C",
  "firmware_core_type": 1,
  "firmware_core_type_hex": "0x01",
  "composition_hash": 2992818592,
  "composition_hash_hex": "0xB262C9A0",
  "element_count": 1
}
```

The `metadata_hex` field contains the complete binary metadata as a hex string,
which can be used directly with mesh shell commands like:
```
mesh models dfu slot add 0 <metadata_hex>
```

## Composition Data

The script builds Composition Data Page 0 with this structure:

```
Offset | Size | Field
-------|------|--------
0      | 2    | CID (Company ID)
2      | 2    | PID (Product ID)
4      | 2    | VID (Version ID)
6      | 2    | CRPL
8      | 2    | Features

For each element:
0      | 2    | Location
2      | 1    | SIG model count
3      | 1    | Vendor model count
4      | 2*N  | SIG model IDs
4+2*N  | 4*M  | Vendor models (CID + Model ID)
```

## Feature Flags

Feature bits in the composition data:
- **0x0001** - Relay
- **0x0002** - GATT Proxy
- **0x0004** - Friend
- **0x0008** - Low Power Node

## Troubleshooting

### "cryptography library unavailable - using CRC32 placeholder"

The script uses CRC32 as a placeholder hash if the cryptography library is not installed. Install it for proper AES-CMAC:

```bash
pip install cryptography
```

### "Could not extract composition from ELF, using minimal defaults"

The script currently uses default composition data (1 element with CFG_SRV, HEALTH_SRV, and DFU_SRV). This is safe for testing but may not match your actual application composition.

To use accurate composition data, ensure your application defines its composition in a standard way that can be extracted from the ELF symbol table.

### "Firmware file not found"

Ensure your build directory contains `zephyr/zephyr.signed.hex` or specify a custom firmware file with `--firmware`.

## Validation

To validate the created archive:

```bash
# List contents
tar -tzf firmware_archive.tar.gz

# View manifest
tar -xzOf firmware_archive.tar.gz manifest.json | python3 -m json.tool

# Inspect metadata binary
tar -xzOf firmware_archive.tar.gz metadata.bin | xxd
```

## References

- Bluetooth Mesh Device Firmware Update Model Specification v1.0
- Zephyr DFU Metadata Implementation: `zephyr/subsys/bluetooth/mesh/dfu_metadata.c`
- Composition Data Format: `zephyr/subsys/bluetooth/mesh/access.c`

## License

Copyright (c) 2026 Texas Instruments Incorporated
SPDX-License-Identifier: Apache-2.0

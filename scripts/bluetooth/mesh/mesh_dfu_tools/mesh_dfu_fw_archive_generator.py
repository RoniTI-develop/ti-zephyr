#!/usr/bin/env python3
"""
BLE Mesh DFU Firmware Archive Generator

Creates Bluetooth SIG compliant firmware archive files (.tar.gz) for
BLE Mesh Device Firmware Update (DFU). Extracts metadata from Zephyr
build artifacts and packages firmware with metadata according to the
Mesh Device Firmware Update Model specification.

Copyright (c) 2026 Texas Instruments Incorporated
SPDX-License-Identifier: Apache-2.0
"""

import argparse
import json
import logging
import os
import re
import struct
import sys
import tarfile
import time
import zlib
from dataclasses import dataclass, field
from io import BytesIO
from pathlib import Path
from typing import List, Optional, Tuple

# Configure module logger
logger = logging.getLogger(__name__)


# ============================================================================
# Exception Classes
# ============================================================================

class BuildArtifactError(Exception):
    """Base exception for build artifact issues"""
    pass


class ConfigParseError(BuildArtifactError):
    """Failed to parse .config file"""
    pass


class ELFParseError(BuildArtifactError):
    """Failed to extract data from ELF file"""
    pass


class MetadataEncodeError(BuildArtifactError):
    """Failed to encode metadata"""
    pass


class ArchiveCreationError(BuildArtifactError):
    """Failed to create firmware archive"""
    pass


# ============================================================================
# Data Classes
# ============================================================================

@dataclass
class FirmwareVersion:
    """
    Firmware version information.

    Binary encoding: 8 bytes total
    - major: uint8 (1 byte)
    - minor: uint8 (1 byte)
    - revision: uint16 LE (2 bytes)
    - build_num: uint32 LE (4 bytes)
    """
    major: int = 0
    minor: int = 0
    revision: int = 0
    build_num: int = 0

    def __str__(self) -> str:
        return f"{self.major}.{self.minor}.{self.revision}+{self.build_num}"


@dataclass
class Element:
    """
    BLE Mesh element definition.

    Binary encoding per element:
    - location: uint16 LE (2 bytes)
    - sig_model_count: uint8 (1 byte)
    - vnd_model_count: uint8 (1 byte)
    - sig_models: list of uint16 LE (2 bytes each)
    - vnd_models: list of (uint16 LE company, uint16 LE model_id) (4 bytes each)
    """
    location: int = 0
    sig_models: List[int] = field(default_factory=list)
    vendor_models: List[Tuple[int, int]] = field(default_factory=list)

    def binary_size(self) -> int:
        """Calculate binary size of this element"""
        return 4 + (len(self.sig_models) * 2) + (len(self.vendor_models) * 4)


@dataclass
class CompositionDataPage0:
    """
    BLE Mesh Composition Data Page 0.

    Binary encoding:
    - cid: uint16 LE (Company ID)
    - pid: uint16 LE (Product ID)
    - vid: uint16 LE (Version ID)
    - crpl: uint16 LE (Replay Protection List size)
    - features: uint16 LE (Feature bitmask)
    - elements: array of Element structures

    Feature bits:
    - 0x0001: Relay
    - 0x0002: Proxy
    - 0x0004: Friend
    - 0x0008: Low Power
    """
    cid: int = 0x0000
    pid: int = 0x0000
    vid: int = 0x0000
    crpl: int = 10
    features: int = 0x0000
    elements: List[Element] = field(default_factory=list)

    def binary_size(self) -> int:
        """Calculate total binary size of composition data"""
        size = 10  # Header: cid(2) + pid(2) + vid(2) + crpl(2) + features(2)
        for elem in self.elements:
            size += elem.binary_size()
        return size


@dataclass
class FirmwareMetadata:
    """
    BLE Mesh DFU firmware metadata.

    Binary encoding:
    Bytes 0-11 (always present):
      0: major (uint8)
      1: minor (uint8)
      2-3: revision (uint16 LE)
      4-7: build_num (uint32 LE)
      8-10: fw_size (24-bit LE)
      11: fw_core_type (uint8)

    Bytes 12-17 (only if fw_core_type & 0x01):
      12-15: comp_hash (uint32 LE)
      16-17: elem_count (uint16 LE)

    Bytes 18+ (optional):
      user_data (variable length)
    """
    fw_version: FirmwareVersion = field(default_factory=FirmwareVersion)
    fw_size: int = 0
    fw_core_type: int = 0x01  # APP core type
    comp_hash: int = 0
    elem_count: int = 0
    user_data: Optional[bytes] = None

    def binary_size(self) -> int:
        """Calculate binary size of metadata"""
        size = 12  # Base fields
        if self.fw_core_type & 0x01:
            size += 6  # comp_hash (4) + elem_count (2)
        if self.user_data:
            size += len(self.user_data)
        return size


# ============================================================================
# Configuration Parser
# ============================================================================

class ConfigParser:
    """Extract metadata from Zephyr .config file"""

    # Regex patterns for extracting Kconfig values
    KCONFIG_PATTERNS = {
        'company_id': r'CONFIG_BT_COMPANY_ID=(0x[0-9A-Fa-f]+|\d+)',
        'crpl': r'CONFIG_BT_MESH_CRPL=(\d+)',
        'version': r'CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION="([^"]+)"',
        'relay': r'CONFIG_BT_MESH_RELAY=y',
        'proxy': r'CONFIG_BT_MESH_GATT_PROXY=y',
        'friend': r'CONFIG_BT_MESH_FRIEND=y',
        'low_power': r'CONFIG_BT_MESH_LOW_POWER=y',
        'model_extensions': r'CONFIG_BT_MESH_MODEL_EXTENSIONS=y',
        'label_count': r'CONFIG_BT_MESH_LABEL_COUNT=(\d+)',
        'large_comp_data': r'CONFIG_BT_MESH_LARGE_COMP_DATA_SRV=y',
    }

    # Feature bit definitions (from access.c:426-440)
    BT_MESH_FEAT_RELAY = 0x0001
    BT_MESH_FEAT_PROXY = 0x0002
    BT_MESH_FEAT_FRIEND = 0x0004
    BT_MESH_FEAT_LOW_POWER = 0x0008

    def __init__(self, config_path: Path):
        """
        Initialize parser with .config file path.

        Args:
            config_path: Path to Zephyr .config file
        """
        self.config_path = config_path
        self.config_content = ""

        if not config_path.exists():
            raise ConfigParseError(f"Config file not found: {config_path}")

        with open(config_path, 'r') as f:
            self.config_content = f.read()

    def extract_company_id(self) -> int:
        """Extract Company ID from CONFIG_BT_COMPANY_ID"""
        match = re.search(self.KCONFIG_PATTERNS['company_id'], self.config_content)
        if match:
            value = match.group(1)
            cid = int(value, 16 if value.startswith('0x') else 10)
            logger.info(f"  Company ID: 0x{cid:04X} (from CONFIG_BT_COMPANY_ID)")
            return cid
        else:
            logger.warning("  Company ID not found, using default: 0x0000")
            return 0x0000

    def extract_crpl(self) -> int:
        """Extract CRPL from CONFIG_BT_MESH_CRPL"""
        match = re.search(self.KCONFIG_PATTERNS['crpl'], self.config_content)
        if match:
            crpl = int(match.group(1))
            logger.info(f"  CRPL: {crpl} (from CONFIG_BT_MESH_CRPL)")
            return crpl
        else:
            logger.warning("  CRPL not found, using default: 10")
            return 10

    def extract_features(self) -> int:
        """Extract feature flags and build bitmask"""
        features = 0

        relay = bool(re.search(self.KCONFIG_PATTERNS['relay'], self.config_content))
        if relay:
            features |= self.BT_MESH_FEAT_RELAY

        proxy = bool(re.search(self.KCONFIG_PATTERNS['proxy'], self.config_content))
        if proxy:
            features |= self.BT_MESH_FEAT_PROXY

        friend = bool(re.search(self.KCONFIG_PATTERNS['friend'], self.config_content))
        if friend:
            features |= self.BT_MESH_FEAT_FRIEND

        low_power = bool(re.search(self.KCONFIG_PATTERNS['low_power'], self.config_content))
        if low_power:
            features |= self.BT_MESH_FEAT_LOW_POWER

        logger.info(f"  Features: Relay({relay}) Proxy({proxy}) Friend({friend}) "
                   f"LPN({low_power}) = 0x{features:04X}")

        return features

    def extract_version(self) -> FirmwareVersion:
        """
        Extract version from CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION.

        Expected format: "major.minor.revision+build_num"
        Example: "1.0.0+0"
        """
        match = re.search(self.KCONFIG_PATTERNS['version'], self.config_content)
        if not match:
            logger.warning("  Version not found, using default: 0.0.0+0")
            return FirmwareVersion()

        version_str = match.group(1)

        # Parse version string: major.minor.revision+build_num
        version_pattern = r'(\d+)\.(\d+)\.(\d+)\+(\d+)'
        ver_match = re.match(version_pattern, version_str)

        if not ver_match:
            logger.warning(f"  Version string '{version_str}' format unexpected, using defaults")
            return FirmwareVersion()

        version = FirmwareVersion(
            major=int(ver_match.group(1)),
            minor=int(ver_match.group(2)),
            revision=int(ver_match.group(3)),
            build_num=int(ver_match.group(4))
        )

        logger.info(f"  Version: {version_str} → {version}")

        return version

    def calculate_model_struct_size(self) -> int:
        """
        Calculate the size of struct bt_mesh_model based on configuration.

        The struct size varies based on enabled Kconfig options:
        - Base: union(4) + rt*(4) + pub*(4) + keys*(4) + keys_cnt(2) + pad(2)
                + groups*(4) + groups_cnt(2) + pad(2) + op*(4) + cb*(4) = 36 bytes
        - +4 if CONFIG_BT_MESH_LABEL_COUNT > 0 (adds uuids**)
        - +4 if CONFIG_BT_MESH_LARGE_COMP_DATA_SRV=y (adds metadata*)

        Returns:
            Size of struct bt_mesh_model in bytes
        """
        size = 36  # Base size without optional fields

        # Check for LABEL_COUNT (adds uuids pointer)
        label_match = re.search(self.KCONFIG_PATTERNS['label_count'], self.config_content)
        if label_match:
            label_count = int(label_match.group(1))
            if label_count > 0:
                size += 4  # const uint8_t ** const uuids

        # Check for LARGE_COMP_DATA_SRV (adds metadata pointer)
        if re.search(self.KCONFIG_PATTERNS['large_comp_data'], self.config_content):
            size += 4  # const struct bt_mesh_models_metadata_entry * const metadata

        logger.debug(f"  Calculated model struct size: {size} bytes")
        return size


# ============================================================================
# ELF Parser
# ============================================================================

class ELFParser:
    """Extract composition data from ELF file"""

    # Common BLE Mesh SIG Model IDs
    MODEL_ID_CFG_SRV = 0x0000
    MODEL_ID_HEALTH_SRV = 0x0002
    MODEL_ID_DFU_SRV = 0x1400

    def __init__(self, elf_path: Path):
        """
        Initialize parser with ELF file path.

        Args:
            elf_path: Path to zephyr.elf file
        """
        self.elf_path = elf_path

        if not elf_path.exists():
            raise ELFParseError(f"ELF file not found: {elf_path}")

    def extract_composition(self, cid: int, crpl: int, features: int,
                          model_struct_size: int = 40) -> CompositionDataPage0:
        """
        Extract composition data from ELF.

        Args:
            cid: Company ID (from config)
            crpl: CRPL value (from config)
            features: Feature bitmask (from config)
            model_struct_size: Size of struct bt_mesh_model (from config)

        Returns:
            CompositionDataPage0 with extracted or default values
        """
        # Try multiple extraction methods
        comp_data = None

        # Method 1: Try pyelftools
        try:
            comp_data = self._extract_with_pyelftools(cid, crpl, features, model_struct_size)
            if comp_data:
                logger.info("  Extracted composition data using pyelftools")
                return comp_data
        except Exception as e:
            logger.debug(f"  pyelftools extraction failed: {e}")

        # Method 2: Try external tools
        try:
            comp_data = self._extract_with_external_tools(cid, crpl, features)
            if comp_data:
                logger.info("  Extracted composition data using external tools")
                return comp_data
        except Exception as e:
            logger.debug(f"  External tools extraction failed: {e}")

        # Fallback: Use minimal default composition
        logger.warning("  Could not extract composition from ELF, using minimal defaults")
        return self._get_default_composition(cid, crpl, features)

    def _extract_with_pyelftools(self, cid: int, crpl: int, features: int,
                                model_struct_size: int) -> Optional[CompositionDataPage0]:
        """Extract using pyelftools library"""
        try:
            from elftools.elf.elffile import ELFFile
        except ImportError:
            logger.debug("  pyelftools not available")
            return None

        try:
            with open(self.elf_path, 'rb') as f:
                elf = ELFFile(f)

                # Find the 'comp' symbol in symbol table
                symtab = elf.get_section_by_name('.symtab')
                if not symtab:
                    logger.debug("  No .symtab section found")
                    return None

                comp_symbol = None
                for symbol in symtab.iter_symbols():
                    if symbol.name == 'comp':
                        comp_symbol = symbol
                        break

                if not comp_symbol:
                    logger.debug("  'comp' symbol not found")
                    return None

                # Get rodata section (may or may not have dot prefix)
                rodata = elf.get_section_by_name('.rodata')
                if not rodata:
                    rodata = elf.get_section_by_name('rodata')
                if not rodata:
                    logger.debug("  No rodata section found")
                    return None

                # Calculate offset within .rodata section
                comp_addr = comp_symbol['st_value']
                section_offset = comp_addr - rodata['sh_addr']

                # Read struct bt_mesh_comp (16 bytes on ARM32)
                comp_data = rodata.data()[section_offset:section_offset + 16]

                logger.debug(f"  Reading comp at addr=0x{comp_addr:08X}, "
                           f"section_offset=0x{section_offset:X}, size={len(comp_data)}")
                logger.debug(f"  comp_data hex: {comp_data.hex()}")

                # Parse struct (little-endian):
                # uint16_t cid, pid, vid (6 bytes)
                # uint16_t padding (2 bytes)
                # uint32_t elem_count (4 bytes)
                # uint32_t elem_ptr (4 bytes)
                # Total: 16 bytes = '<4H2I' = 4 uint16 + 2 uint32
                if len(comp_data) < 16:
                    logger.debug(f"  Insufficient data: got {len(comp_data)}, need 16")
                    return None

                extracted_cid, extracted_pid, extracted_vid, pad, elem_count, elem_ptr = \
                    struct.unpack('<4H2I', comp_data)

                logger.debug(f"  Extracted comp: CID=0x{extracted_cid:04X}, PID=0x{extracted_pid:04X}, "
                           f"VID=0x{extracted_vid:04X}, elem_count={elem_count}")

                # Extract elements array
                elements = []
                if elem_count > 0 and elem_ptr != 0:
                    elem_offset = elem_ptr - rodata['sh_addr']

                    for i in range(elem_count):
                        # Each element is 16 bytes
                        elem_start = elem_offset + (i * 16)
                        elem_bytes = rodata.data()[elem_start:elem_start + 16]

                        # Parse element structure (16 bytes):
                        # uint32_t rt_ptr (4 bytes, skip)
                        # uint16_t loc (2 bytes)
                        # uint8_t model_count (1 byte)
                        # uint8_t vnd_model_count (1 byte)
                        # uint32_t models_ptr (4 bytes)
                        # uint32_t vnd_models_ptr (4 bytes)
                        # Total = 16 bytes = '<IH2B2I'
                        rt_ptr, loc, model_count, vnd_model_count, models_ptr, vnd_models_ptr = \
                            struct.unpack('<IH2B2I', elem_bytes)

                        logger.debug(f"  Element {i}: loc=0x{loc:04X}, models={model_count}, "
                                   f"vnd_models={vnd_model_count}")

                        # Extract SIG model IDs
                        sig_models = []
                        if model_count > 0 and models_ptr != 0:
                            models_offset = models_ptr - rodata['sh_addr']
                            # Read model IDs from array of bt_mesh_model structures
                            # The model ID is in the first 2 bytes (union with id field)
                            for j in range(model_count):
                                # Use calculated model struct size (configuration-dependent)
                                model_start = models_offset + (j * model_struct_size)
                                model_id_bytes = rodata.data()[model_start:model_start + 2]
                                if len(model_id_bytes) >= 2:
                                    model_id = struct.unpack('<H', model_id_bytes)[0]
                                    sig_models.append(model_id)

                        # Extract vendor model IDs
                        vendor_models = []
                        if vnd_model_count > 0 and vnd_models_ptr != 0:
                            vnd_models_offset = vnd_models_ptr - rodata['sh_addr']
                            for j in range(vnd_model_count):
                                # Read first 4 bytes (company ID + model ID from union.vnd)
                                vnd_start = vnd_models_offset + (j * model_struct_size)
                                vnd_bytes = rodata.data()[vnd_start:vnd_start + 4]
                                if len(vnd_bytes) >= 4:
                                    company, model_id = struct.unpack('<HH', vnd_bytes)
                                    vendor_models.append((company, model_id))

                        elements.append(Element(
                            location=loc,
                            sig_models=sig_models,
                            vendor_models=vendor_models
                        ))

                # Return extracted composition data
                return CompositionDataPage0(
                    cid=extracted_cid,
                    pid=extracted_pid,
                    vid=extracted_vid,
                    crpl=crpl,
                    features=features,
                    elements=elements
                )

        except Exception as e:
            logger.debug(f"  pyelftools extraction failed: {e}")
            return None

    def _extract_with_external_tools(self, cid: int, crpl: int, features: int) -> Optional[CompositionDataPage0]:
        """Extract using nm/readelf/objdump"""
        # This is a placeholder - full implementation would:
        # 1. Use nm to find symbol addresses
        # 2. Use objcopy to extract sections
        # 3. Parse binary data
        # For now, return None to trigger fallback
        return None

    def _get_default_composition(self, cid: int, crpl: int, features: int) -> CompositionDataPage0:
        """
        Get minimal default composition data.

        Default: 1 element with CFG_SRV, HEALTH_SRV, and DFU_SRV models
        """
        logger.warning("  Using default composition: 1 element with CFG_SRV + HEALTH_SRV + DFU_SRV")

        element = Element(
            location=0x0000,
            sig_models=[
                self.MODEL_ID_CFG_SRV,
                self.MODEL_ID_HEALTH_SRV,
                self.MODEL_ID_DFU_SRV
            ],
            vendor_models=[]
        )

        return CompositionDataPage0(
            cid=cid,
            pid=0x0000,
            vid=0x0000,
            crpl=crpl,
            features=features,
            elements=[element]
        )


# ============================================================================
# Composition Data Builder
# ============================================================================

class CompositionDataBuilder:
    """Build Composition Data Page 0 binary format"""

    @staticmethod
    def encode(comp: CompositionDataPage0) -> bytes:
        """
        Encode Composition Data Page 0 to binary format.

        Format (all little-endian):
          Offset | Size | Field
          -------|------|--------
          0      | 2    | CID
          2      | 2    | PID
          4      | 2    | VID
          6      | 2    | CRPL
          8      | 2    | Features

          For each element:
          0      | 2    | Location
          2      | 1    | SIG model count
          3      | 1    | Vendor model count
          4      | 2*N  | SIG model IDs
          4+2*N  | 4*M  | Vendor models (CID + Model ID)

        Args:
            comp: CompositionDataPage0 to encode

        Returns:
            Binary encoded composition data
        """
        buf = bytearray()

        # Header (10 bytes)
        buf.extend(struct.pack('<H', comp.cid))
        buf.extend(struct.pack('<H', comp.pid))
        buf.extend(struct.pack('<H', comp.vid))
        buf.extend(struct.pack('<H', comp.crpl))
        buf.extend(struct.pack('<H', comp.features))

        # Elements
        for elem in comp.elements:
            buf.extend(struct.pack('<H', elem.location))
            buf.extend(struct.pack('B', len(elem.sig_models)))
            buf.extend(struct.pack('B', len(elem.vendor_models)))

            # SIG models
            for model_id in elem.sig_models:
                buf.extend(struct.pack('<H', model_id))

            # Vendor models
            for company, model_id in elem.vendor_models:
                buf.extend(struct.pack('<HH', company, model_id))

        logger.debug(f"  Composition Data Page 0: {len(buf)} bytes")
        logger.debug(f"  Hex: {buf.hex()}")

        return bytes(buf)


# ============================================================================
# Composition Hash Computer
# ============================================================================

class CompositionHashComputer:
    """Compute AES-CMAC hash of composition data"""

    @staticmethod
    def compute_hash(comp_page_0: bytes, key: Optional[bytes] = None) -> Tuple[int, bool]:
        """
        Compute AES-CMAC-128 hash of composition data.

        Args:
            comp_page_0: Binary composition data page 0
            key: 16-byte AES key (default: zero key)

        Returns:
            Tuple of (hash as uint32, using_placeholder bool)
        """
        if key is None:
            key = bytes(16)  # Zero key default

        if len(key) != 16:
            raise ValueError(f"Key must be 16 bytes, got {len(key)}")

        # Try to use cryptography library
        try:
            from cryptography.hazmat.primitives import cmac
            from cryptography.hazmat.primitives.ciphers import algorithms
            from cryptography.hazmat.backends import default_backend

            c = cmac.CMAC(algorithms.AES(key), backend=default_backend())
            c.update(comp_page_0)
            mac = c.finalize()

            # Return first 4 bytes as LE32
            hash_value = struct.unpack('<I', mac[:4])[0]
            logger.info(f"  Composition Hash: 0x{hash_value:08X} (AES-CMAC)")
            return hash_value, False

        except ImportError:
            # Fallback to CRC32 placeholder
            hash_value = zlib.crc32(comp_page_0) & 0xFFFFFFFF
            logger.warning("  cryptography library not available - using CRC32 placeholder")
            logger.warning(f"  Composition Hash: 0x{hash_value:08X} (PLACEHOLDER)")
            return hash_value, True


# ============================================================================
# Metadata Encoder
# ============================================================================

class MetadataEncoder:
    """Encode DFU metadata to binary format"""

    @staticmethod
    def encode(metadata: FirmwareMetadata) -> bytes:
        """
        Encode firmware metadata to binary format.

        Format:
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

        Args:
            metadata: FirmwareMetadata to encode

        Returns:
            Binary encoded metadata
        """
        buf = bytearray()

        # Always present (12 bytes)
        buf.append(metadata.fw_version.major)
        buf.append(metadata.fw_version.minor)
        buf.extend(struct.pack('<H', metadata.fw_version.revision))
        buf.extend(struct.pack('<I', metadata.fw_version.build_num))
        buf.extend(metadata.fw_size.to_bytes(3, 'little'))  # 24-bit LE
        buf.append(metadata.fw_core_type)

        # APP core fields (6 bytes) - only if APP bit set
        if metadata.fw_core_type & 0x01:
            buf.extend(struct.pack('<I', metadata.comp_hash))
            buf.extend(struct.pack('<H', metadata.elem_count))

        # Optional user data
        if metadata.user_data:
            buf.extend(metadata.user_data)

        logger.info(f"  Metadata: {len(buf)} bytes")
        logger.debug(f"  Hex: {buf.hex()}")

        return bytes(buf)

    @staticmethod
    def generate_firmware_id(metadata: FirmwareMetadata) -> str:
        """
        Generate firmware ID for manifest.

        Format (Base16/hex, uppercase):
          Byte 0: fw_core_type
          Byte 1: major
          Byte 2: minor
          Bytes 3-4: revision (le16)
          Bytes 5-8: build_num (le32)
          Bytes 9-11: fw_size (le24)

        Args:
            metadata: FirmwareMetadata

        Returns:
            Firmware ID string (uppercase hex)
        """
        buf = bytearray()
        buf.append(metadata.fw_core_type)
        buf.append(metadata.fw_version.major)
        buf.append(metadata.fw_version.minor)
        buf.extend(struct.pack('<H', metadata.fw_version.revision))
        buf.extend(struct.pack('<I', metadata.fw_version.build_num))
        buf.extend(metadata.fw_size.to_bytes(3, 'little'))

        return buf.hex().upper()

    @staticmethod
    def to_json_dict(metadata: FirmwareMetadata, firmware_id: str, metadata_bin: bytes) -> dict:
        """
        Convert firmware metadata to JSON-serializable dictionary.

        Args:
            metadata: FirmwareMetadata to convert
            firmware_id: Firmware ID hex string
            metadata_bin: Binary-encoded metadata

        Returns:
            Dictionary with metadata in human-readable format
        """
        json_dict = {
            "firmware_id": firmware_id,
            "metadata_hex": metadata_bin.hex().upper(),
            "firmware_version": {
                "major": metadata.fw_version.major,
                "minor": metadata.fw_version.minor,
                "revision": metadata.fw_version.revision,
                "build_num": metadata.fw_version.build_num,
                "string": str(metadata.fw_version)
            },
            "firmware_size": metadata.fw_size,
            "firmware_size_hex": f"0x{metadata.fw_size:X}",
            "firmware_core_type": metadata.fw_core_type,
            "firmware_core_type_hex": f"0x{metadata.fw_core_type:02X}",
            "composition_hash": metadata.comp_hash,
            "composition_hash_hex": f"0x{metadata.comp_hash:08X}",
            "element_count": metadata.elem_count
        }

        if metadata.user_data:
            json_dict["user_data"] = {
                "size_bytes": len(metadata.user_data),
                "hex": metadata.user_data.hex().upper()
            }

        return json_dict


# ============================================================================
# Archive Builder
# ============================================================================

class ArchiveBuilder:
    """Create firmware archive (.tar.gz)"""

    @staticmethod
    def create_manifest(firmware_file: str, metadata_file: str, firmware_id: str) -> dict:
        """
        Create manifest.json structure.

        Args:
            firmware_file: Firmware image filename
            metadata_file: Metadata filename
            firmware_id: Firmware ID (hex string)

        Returns:
            Manifest dictionary
        """
        manifest = {
            "manifest": {
                "firmware": {
                    "firmware_image_file": firmware_file,
                    "firmware_id": firmware_id,
                }
            }
        }

        if metadata_file:
            manifest["manifest"]["firmware"]["metadata_file"] = metadata_file

        return manifest

    @staticmethod
    def hex_to_bin(hex_path: Path) -> bytes:
        """
        Convert Intel HEX file to binary.

        Args:
            hex_path: Path to .hex file

        Returns:
            Binary data
        """
        try:
            from intelhex import IntelHex
            ih = IntelHex(str(hex_path))
            return ih.tobinarray().tobytes()
        except ImportError:
            # Fallback: try objcopy
            import subprocess
            import tempfile

            with tempfile.NamedTemporaryFile(suffix='.bin', delete=False) as tmp:
                tmp_path = tmp.name

            try:
                result = subprocess.run(
                    ['objcopy', '-I', 'ihex', '-O', 'binary', str(hex_path), tmp_path],
                    capture_output=True,
                    check=True
                )

                with open(tmp_path, 'rb') as f:
                    return f.read()
            finally:
                if os.path.exists(tmp_path):
                    os.unlink(tmp_path)

    @staticmethod
    def create_archive(output_path: Path, firmware_data: bytes,
                      metadata_bin: bytes, metadata: FirmwareMetadata,
                      firmware_id: str, manifest: dict) -> None:
        """
        Create firmware archive (.tar.gz).

        Args:
            output_path: Output archive path
            firmware_data: Binary firmware data
            metadata_bin: Binary metadata
            metadata: FirmwareMetadata object
            firmware_id: Firmware ID hex string
            manifest: Manifest dictionary
        """
        # Get current time for file timestamps
        current_time = time.time()

        with tarfile.open(output_path, 'w:gz') as tar:
            # Add manifest.json
            manifest_json = json.dumps(manifest, indent=2)
            manifest_info = tarfile.TarInfo('manifest.json')
            manifest_info.size = len(manifest_json)
            manifest_info.mtime = current_time
            tar.addfile(manifest_info, BytesIO(manifest_json.encode('utf-8')))
            logger.info(f"  Added: manifest.json ({len(manifest_json)} bytes)")

            # Add firmware.bin
            firmware_info = tarfile.TarInfo('firmware.bin')
            firmware_info.size = len(firmware_data)
            firmware_info.mtime = current_time
            tar.addfile(firmware_info, BytesIO(firmware_data))
            logger.info(f"  Added: firmware.bin ({len(firmware_data)} bytes)")

            # Add metadata.bin
            metadata_info = tarfile.TarInfo('metadata.bin')
            metadata_info.size = len(metadata_bin)
            metadata_info.mtime = current_time
            tar.addfile(metadata_info, BytesIO(metadata_bin))
            logger.info(f"  Added: metadata.bin ({len(metadata_bin)} bytes)")

            # Add metadata.json
            metadata_json_dict = MetadataEncoder.to_json_dict(metadata, firmware_id, metadata_bin)
            metadata_json_str = json.dumps(metadata_json_dict, indent=2)
            metadata_json_info = tarfile.TarInfo('metadata.json')
            metadata_json_info.size = len(metadata_json_str)
            metadata_json_info.mtime = current_time
            tar.addfile(metadata_json_info, BytesIO(metadata_json_str.encode('utf-8')))
            logger.info(f"  Added: metadata.json ({len(metadata_json_str)} bytes)")


# ============================================================================
# Main Application
# ============================================================================

def main():
    """Main application entry point"""

    # Parse command line arguments
    parser = argparse.ArgumentParser(
        description='Create BLE Mesh DFU firmware archive from Zephyr build',
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  # Basic usage with build directory
  %(prog)s build_mesh_dfu_target_friend

  # Specify output path and custom key
  %(prog)s build_dir -o firmware_v1.0.0.tar.gz --key 00112233445566778899AABBCCDDEEFF

  # Verbose output for debugging
  %(prog)s build_dir -v
"""
    )

    parser.add_argument('build_dir',
                       help='Path to Zephyr build directory')
    parser.add_argument('-o', '--output',
                       default='mesh_dfu_firmware.tar.gz',
                       help='Output archive path (default: mesh_dfu_firmware.tar.gz)')
    parser.add_argument('--firmware',
                       help='Override firmware file path (default: zephyr/zephyr.signed.hex)')
    parser.add_argument('--key',
                       help='128-bit AES key for composition hash (32 hex chars). Default: zero key')
    parser.add_argument('--user-data',
                       help='Optional user data file to include in metadata')
    parser.add_argument('-v', '--verbose',
                       action='store_true',
                       help='Verbose output with detailed extraction logs')
    parser.add_argument('--no-metadata',
                       action='store_true',
                       help='Create archive without metadata file')
    parser.add_argument('--validate-only',
                       action='store_true',
                       help='Validate build artifacts without creating archive')

    args = parser.parse_args()

    # Configure logging
    logging.basicConfig(
        format='%(levelname)s: %(message)s',
        level=logging.DEBUG if args.verbose else logging.INFO
    )

    logger.info("BLE Mesh DFU Firmware Archive Generator")
    logger.info("=" * 60)

    try:
        # Validate build directory
        build_dir = Path(args.build_dir)
        if not build_dir.exists():
            raise BuildArtifactError(f"Build directory not found: {build_dir}")

        logger.info(f"Build directory: {build_dir}")

        # Parse configuration
        logger.info("Extracting configuration from .config")
        config_path = build_dir / "zephyr" / ".config"
        config_parser = ConfigParser(config_path)

        cid = config_parser.extract_company_id()
        crpl = config_parser.extract_crpl()
        features = config_parser.extract_features()
        version = config_parser.extract_version()

        # Calculate model struct size based on configuration
        model_struct_size = config_parser.calculate_model_struct_size()

        # Parse ELF and extract composition data
        logger.info("Extracting composition data from ELF")
        elf_path = build_dir / "zephyr" / "zephyr.elf"
        elf_parser = ELFParser(elf_path)
        comp_data = elf_parser.extract_composition(cid, crpl, features, model_struct_size)

        # Known SIG Model IDs for better readability
        KNOWN_MODELS = {
            0x0000: "Configuration Server",
            0x0001: "Configuration Client",
            0x0002: "Health Server",
            0x0003: "Health Client",
            0x1000: "Generic OnOff Server",
            0x1001: "Generic OnOff Client",
            0x1002: "Generic Level Server",
            0x1003: "Generic Level Client",
            0x1400: "BLOB Transfer Server",
            0x1401: "BLOB Transfer Client",
            0x1402: "Firmware Update Server",
            0x1403: "Firmware Update Client",
            0x1404: "Firmware Distribution Server",
            0x1405: "Firmware Distribution Client",
        }

        logger.info("Building Composition Data Page 0")
        logger.info(f"  CID=0x{comp_data.cid:04X}, PID=0x{comp_data.pid:04X}, VID=0x{comp_data.vid:04X}")
        logger.info(f"  Element count: {len(comp_data.elements)}")
        logger.info("")
        for i, elem in enumerate(comp_data.elements):
            logger.info(f"  Element {i}:")
            logger.info(f"    Location: 0x{elem.location:04X}")
            logger.info(f"    SIG Models: {len(elem.sig_models)}")
            for model_id in elem.sig_models:
                model_name = KNOWN_MODELS.get(model_id, "Unknown")
                logger.info(f"      - 0x{model_id:04X}: {model_name}")
            if elem.vendor_models:
                logger.info(f"    Vendor Models: {len(elem.vendor_models)}")
                for company, model_id in elem.vendor_models:
                    logger.info(f"      - Company: 0x{company:04X}, Model: 0x{model_id:04X}")
            logger.info("")

        # Encode composition data
        comp_page_0 = CompositionDataBuilder.encode(comp_data)

        # Compute composition hash
        logger.info("Computing composition hash")
        key = None
        if args.key:
            try:
                key = bytes.fromhex(args.key)
                if len(key) != 16:
                    raise ValueError("Key must be 16 bytes (32 hex characters)")
                logger.info("  Using provided AES key")
            except ValueError as e:
                logger.error(f"Invalid key: {e}")
                return 1
        else:
            logger.info("  Using zero key (default)")

        comp_hash, using_placeholder = CompositionHashComputer.compute_hash(comp_page_0, key)

        # Load firmware file
        if args.firmware:
            firmware_path = Path(args.firmware)
        else:
            firmware_path = build_dir / "zephyr" / "zephyr.signed.hex"

        if not firmware_path.exists():
            raise BuildArtifactError(f"Firmware file not found: {firmware_path}")

        logger.info(f"Loading firmware from {firmware_path.name}")

        if firmware_path.suffix == '.hex':
            firmware_data = ArchiveBuilder.hex_to_bin(firmware_path)
        else:
            with open(firmware_path, 'rb') as f:
                firmware_data = f.read()

        firmware_size = len(firmware_data)
        logger.info(f"  Firmware size: {firmware_size} bytes (0x{firmware_size:X})")

        # Load optional user data
        user_data = None
        if args.user_data:
            user_data_path = Path(args.user_data)
            if user_data_path.exists():
                with open(user_data_path, 'rb') as f:
                    user_data = f.read()
                logger.info(f"  User data: {len(user_data)} bytes")
            else:
                logger.warning(f"  User data file not found: {user_data_path}")

        # Build metadata
        logger.info("Encoding metadata")
        metadata = FirmwareMetadata(
            fw_version=version,
            fw_size=firmware_size,
            fw_core_type=0x01,  # APP core
            comp_hash=comp_hash,
            elem_count=len(comp_data.elements),
            user_data=user_data
        )

        metadata_bin = MetadataEncoder.encode(metadata)
        firmware_id = MetadataEncoder.generate_firmware_id(metadata)

        logger.info(f"  Firmware ID: {firmware_id}")

        if args.validate_only:
            logger.info("="* 60)
            logger.info("Validation complete (--validate-only, no archive created)")
            if using_placeholder:
                logger.warning("WARNING: Composition hash is a placeholder!")
                logger.warning("Install cryptography library: pip install cryptography")
            return 0

        # Create manifest
        logger.info("Creating manifest")
        manifest = ArchiveBuilder.create_manifest(
            firmware_file="firmware.bin",
            metadata_file="metadata.bin" if not args.no_metadata else "",
            firmware_id=firmware_id
        )

        # Create archive
        output_path = Path(args.output)
        logger.info(f"Creating firmware archive: {output_path}")

        ArchiveBuilder.create_archive(
            output_path=output_path,
            firmware_data=firmware_data,
            metadata_bin=metadata_bin,
            metadata=metadata,
            firmware_id=firmware_id,
            manifest=manifest
        )

        # Success!
        logger.info("=" * 60)
        logger.info(f"SUCCESS: Created {output_path} ({output_path.stat().st_size / 1024:.1f} KB)")

        if using_placeholder:
            logger.warning("=" * 60)
            logger.warning("WARNING: COMPOSITION HASH IS A PLACEHOLDER (CRC32)")
            logger.warning("This archive is NOT valid for production use!")
            logger.warning("Install cryptography library: pip install cryptography")
            logger.warning("=" * 60)

        return 0

    except Exception as e:
        logger.error(f"Error: {e}")
        if args.verbose:
            import traceback
            traceback.print_exc()
        return 1


if __name__ == '__main__':
    sys.exit(main())

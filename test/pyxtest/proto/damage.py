# SPDX-License-Identifier: MIT
#
# DAMAGE extension protocol request builders

import struct
from dataclasses import dataclass

# Damage minor opcodes
DamageQueryVersion = 0
DamageCreate = 1
DamageDestroy = 2
DamageSubtract = 3
DamageAdd = 4

# Damage report levels
DamageReportRawRectangles = 0
DamageReportDeltaRectangles = 1
DamageReportBoundingBox = 2
DamageReportNonEmpty = 3


@dataclass
class Rectangle:
    """Rectangle structure (x, y, width, height)."""

    x: int
    y: int
    width: int
    height: int


@dataclass
class QueryVersionRequest:
    """DamageQueryVersion request."""

    opcode: int
    client_major: int = 1
    client_minor: int = 1

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBHII",
            self.opcode,
            DamageQueryVersion,
            3,  # request length in 4-byte units
            self.client_major,
            self.client_minor,
        )


@dataclass
class CreateRequest:
    """DamageCreate request."""

    opcode: int
    damage: int
    drawable: int
    level: int = DamageReportRawRectangles

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBHIIB xxx",
            self.opcode,
            DamageCreate,
            4,  # request length in 4-byte units
            self.damage,
            self.drawable,
            self.level,
        )


@dataclass
class DestroyRequest:
    """DamageDestroy request."""

    opcode: int
    damage: int

    def to_bytes(self, byte_order: str = "<") -> bytes:
        return struct.pack(
            f"{byte_order}BBHI",
            self.opcode,
            DamageDestroy,
            2,  # request length in 4-byte units
            self.damage,
        )


@dataclass
class NotifyEvent:
    """DamageNotify event.

    Wire format (32 bytes):
        CARD8    type        (first_event + DamageNotify)
        CARD8    level       (includes MORE flag in bit 0x80)
        CARD16   sequence
        CARD32   drawable
        CARD32   damage
        CARD32   timestamp
        CARD16   area.x
        CARD16   area.y
        CARD16   area.width
        CARD16   area.height
        CARD16   geometry.x
        CARD16   geometry.y
        CARD16   geometry.width
        CARD16   geometry.height

    Note: The level field contains both the damage report level (0-3)
    and the MORE flag (0x80) indicating if additional damage events follow.
    """

    level: int
    sequence: int
    drawable: int
    damage: int
    timestamp: int
    area: Rectangle
    geometry: Rectangle

    @classmethod
    def from_bytes(cls, data: bytes, byte_order: str = "<") -> "NotifyEvent":
        """Parse a DamageNotify event from raw bytes."""
        if len(data) < 32:
            raise ValueError(f"DamageNotify event requires 32 bytes, got {len(data)}")

        level, sequence, drawable, damage, timestamp = struct.unpack_from(
            f"{byte_order}BxH III", data, 0
        )

        area_x, area_y, area_width, area_height = struct.unpack_from(
            f"{byte_order}HHHH", data, 16
        )

        geom_x, geom_y, geom_width, geom_height = struct.unpack_from(
            f"{byte_order}HHHH", data, 24
        )

        return cls(
            level=level,
            sequence=sequence,
            drawable=drawable,
            damage=damage,
            timestamp=timestamp,
            area=Rectangle(area_x, area_y, area_width, area_height),
            geometry=Rectangle(geom_x, geom_y, geom_width, geom_height),
        )

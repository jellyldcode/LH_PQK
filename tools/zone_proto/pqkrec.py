"""Reads a recording of the host (.pqkrec, format 2) into arrays.

The lines of a recording: "#PQKREC 2", "H {json}", then "U <host ms> <frame in hex>" for every frame
of the device, and "END ..." last. The frames are those of chapter 5 of the frame table of the host:
0x70 product status, 0x71 zone record, 0x72 six-axis batch with the pressure records behind it.

The sample axis counts every sample the device took while the recording ran, lost ones included.
Time is the place on that axis times the sample period of the header, as in the host.

A recording can hold the same lines twice: the host now and then reads a stretch of the uplink again.
A batch that starts before the count the batches have reached is such a repeat and is left out, and
so is a status frame that falls before the last one.

The samples come out in body axes: X towards the brush head, Z where the bristles point, Y completing
the right-handed set. A recording has them so when its header says IMU revision 4. Revision 3 is
firmware up to V0.0.22, which sent the axes of the chip, Y towards the head and the bristles on the
-Z side: such a recording is turned on reading, the way device/lsm6dsoe.c turns the samples now, and
Recording.chip_axes says that it was.
"""

import json
from dataclasses import dataclass, field

import numpy as np

FRAME_STATUS = 0x70
FRAME_ZONE = 0x71
FRAME_IMU = 0x72
STATUS_SIZE = 32
POINT_SIZE = 12

ACC_G_PER_COUNT = 8.0 / 32768.0  # +-8 g
GYRO_DPS_PER_COUNT = 0.035  # +-1000 dps
CHIP_AXES_REVISION = 3  # The IMU revision of a recording whose samples are in the axes of the chip.

PHASE_NAMES = {
    0: "standby",
    1: "power-on",
    2: "brush",
    3: "pause",
    4: "rebrush-wait",
    5: "rebrush",
    6: "low-battery",
    7: "charge",
    8: "unplug",
    9: "factory",
    10: "power-off",
}
BRUSH_PHASES = (1, 2, 5)  # The phases that count true brushing: power-on, brush, rebrush.


@dataclass
class Status:
    place: int  # On the sample axis: the samples before it had been taken when the frame was sent.
    host_ms: int
    phase: int
    flags: int
    brush_s: int
    zone_s: tuple
    zone: int
    speed: int
    errors: int
    dropped: int
    sequence: int


@dataclass
class Recording:
    path: str
    header: dict
    period_s: float
    acc: np.ndarray  # n x 3, raw counts, body axes
    gyro: np.ndarray  # n x 3, raw counts, body axes
    place: np.ndarray  # n, place on the sample axis
    pressed: np.ndarray  # n, bool: the last valid pressure record before the sample said pressed
    phase: np.ndarray  # n, phase of the status frame that covers the sample, 255 before the first
    lost: int  # samples the counts of the batches skip
    repeated: int = 0  # samples of batches that came a second time, left out
    breaks: list = field(default_factory=list)  # places where an invalid batch says the sensor was not sampling
    statuses: list = field(default_factory=list)
    zone_records: list = field(default_factory=list)  # (place, start second, seconds, zone)
    end_reason: str = ""
    chip_axes: bool = False  # Recorded in the axes of the chip and turned into body axes on reading.

    @property
    def time(self):
        return self.place * self.period_s


def _s16(data, offset):
    value = data[offset] | (data[offset + 1] << 8)
    return value - 65536 if value >= 32768 else value


def _to_body(counts):
    """n x 3 counts in the axes of the chip, in body axes: X is chip Y, Y is chip X, Z is chip -Z."""
    turned = counts[:, [1, 0, 2]].astype(np.int32)
    turned[:, 2] = -turned[:, 2]
    return np.clip(turned, -32768, 32767).astype(np.int16)


def load(path):
    with open(path, "r", encoding="utf-8") as file:
        lines = file.read().split("\n")
    if not lines or not lines[0].startswith("#PQKREC 2"):
        raise ValueError(f"{path}: not a recording of format 2")
    header = {}
    acc, gyro, place, pressed = [], [], [], []
    statuses, zone_records, breaks = [], [], []
    end_reason = ""
    next_place = 0  # Place of the next sample to come.
    next_count = None  # Its count in the device, 16 bits.
    is_pressed = False
    lost = 0
    repeated = 0
    last_status = None

    for line in lines[1:]:
        if line.startswith("H "):
            header = json.loads(line[2:])
            continue
        if line.startswith("END "):
            end_reason = line.split()[-1]
            break
        if not line.startswith("U "):
            continue
        parts = line.split()
        if len(parts) != 3:
            continue
        try:
            frame = bytes.fromhex(parts[2])
        except ValueError:
            continue
        host_ms = int(parts[1])
        if len(frame) == STATUS_SIZE and frame[0] == FRAME_STATUS:
            count = frame[26] | (frame[27] << 8)
            at = next_place
            if next_count is not None:
                # The count of the frame against the count the batches have reached, as a signed step.
                step = (count - next_count) & 0xFFFF
                at = next_place + (step - 65536 if step >= 32768 else step)
            # Read a second time: before the last frame, or the last frame itself (its sequence number
            # makes two frames in a row differ otherwise).
            if statuses and (at < statuses[-1].place or frame == last_status):
                continue
            last_status = frame
            statuses.append(
                Status(
                    place=at,
                    host_ms=host_ms,
                    phase=frame[1],
                    flags=frame[2],
                    brush_s=frame[16],
                    zone_s=tuple(frame[17:23]),
                    zone=frame[23],
                    speed=frame[24] - 256 if frame[24] >= 128 else frame[24],
                    errors=frame[28] | (frame[29] << 8),
                    dropped=frame[30],
                    sequence=frame[31],
                )
            )
        elif len(frame) == 4 and frame[0] == FRAME_ZONE:
            zone_records.append((next_place, frame[1], frame[2], frame[3]))
        elif len(frame) >= 6 and frame[0] == FRAME_IMU:
            first = frame[2] | (frame[3] << 8)
            points = frame[4]
            if len(frame) < 6 + POINT_SIZE * points:
                continue
            records = frame[5 + POINT_SIZE * points]
            if len(frame) != 6 + POINT_SIZE * points + records:
                continue
            tail = frame[6 + POINT_SIZE * points :]
            begin = 0  # Points before this one came already.
            if next_count is not None and first != next_count:
                skipped = (first - next_count) & 0xFFFF
                if skipped >= 0x8000:
                    begin = 0x10000 - skipped
                    if begin >= points:
                        repeated += points
                        continue
                    repeated += begin
                else:
                    lost += skipped
                    next_place += skipped
            if frame[1] & 1:
                breaks.append(next_place)
            record = 0
            for i in range(begin, points):
                # A pressure record: bit 0-4 the point it was read at, bit 6 valid, bit 7 pressed.
                while record < records and (tail[record] & 0x1F) <= i:
                    if tail[record] & 0x40:
                        is_pressed = bool(tail[record] & 0x80)
                    record += 1
                base = 5 + POINT_SIZE * i
                acc.append((_s16(frame, base), _s16(frame, base + 2), _s16(frame, base + 4)))
                gyro.append((_s16(frame, base + 6), _s16(frame, base + 8), _s16(frame, base + 10)))
                place.append(next_place + i - begin)
                pressed.append(is_pressed)
            while record < records:
                if tail[record] & 0x40:
                    is_pressed = bool(tail[record] & 0x80)
                record += 1
            next_place += points - begin
            next_count = (first + points) & 0xFFFF

    period_us = int(header.get("period_us", 0))
    if period_us <= 0:
        raise ValueError(f"{path}: no sample period in the header")
    place = np.asarray(place, dtype=np.int64)
    phase = np.full(len(place), 255, dtype=np.uint8)
    if statuses:
        at = np.asarray([s.place for s in statuses], dtype=np.int64)
        index = np.searchsorted(at, place, side="right") - 1
        known = index >= 0
        phase[known] = np.asarray([s.phase for s in statuses], dtype=np.uint8)[index[known]]
        # The samples before the first status frame belong to the phase it reports.
        phase[~known] = statuses[0].phase
    acc = np.asarray(acc, dtype=np.int16).reshape(-1, 3)
    gyro = np.asarray(gyro, dtype=np.int16).reshape(-1, 3)
    chip_axes = int(header.get("imu_rev", 0)) == CHIP_AXES_REVISION
    if chip_axes:
        acc = _to_body(acc)
        gyro = _to_body(gyro)
    return Recording(
        path=path,
        header=header,
        period_s=period_us / 1.0e6,
        acc=acc,
        gyro=gyro,
        place=place,
        pressed=np.asarray(pressed, dtype=bool),
        phase=phase,
        lost=lost,
        repeated=repeated,
        breaks=breaks,
        statuses=statuses,
        zone_records=zone_records,
        end_reason=end_reason,
        chip_axes=chip_axes,
    )

"""static_call_root_entry_pcs: opt-in call roots for tail-only entries of generated images."""
import binascii
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import compile_overlays as co  # noqa: E402

BASE = 0x80100000
ENTRY = BASE + 0x20


def j(target):
    return 0x08000000 | ((target >> 2) & 0x3FFFFFF)


# A leading `jr ra` keeps the entry from looking like an image start, and the
# entry itself only leaves through `j` outside the image: no return is proven.
WORDS = [0x03E00008, 0] + [0x00001021] * 6 + [0x8FA20010, 0x8FA30014, 0x00621821,
                                                j(BASE + 0x10000), 0]
DATA = struct.pack(f'<{len(WORDS)}I', *WORDS)


def classify(**extra):
    cap = dict(load_addr=hex(BASE), schema='x', function_entry_pcs=[hex(ENTRY)],
               static_discovery_entry_pcs=[hex(ENTRY)],
               producer_ranges=[dict(start=hex(BASE), end=hex(BASE + len(DATA)))], **extra)
    crc = binascii.crc32(DATA) & 0xFFFFFFFF
    with co.image_segment(co.segment_of(BASE)):
        return co.classify_overlay_seeds(cap, DATA, BASE, len(DATA), crc, {})[0]


class TrustedEntryRootsTest(unittest.TestCase):
    def test_record_without_the_field_is_unchanged(self):
        self.assertEqual(classify()[1:], [f'0x{ENTRY:08X}'])

    def test_listed_entry_becomes_a_call_root(self):
        seeds = classify(static_call_root_entry_pcs=[hex(ENTRY)])
        self.assertEqual(seeds[1:], [f'call_root 0x{ENTRY:08X}'])

    def test_entry_outside_the_region_is_ignored(self):
        seeds = classify(static_call_root_entry_pcs=[hex(BASE + 0x1000)])
        self.assertEqual(seeds[1:], [f'0x{ENTRY:08X}'])


if __name__ == '__main__':
    unittest.main()

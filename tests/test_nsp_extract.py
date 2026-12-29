"""Synthetic packages only. Run from the project root with python -m unittest discover -s tests."""
import struct
import unittest
from types import SimpleNamespace
from unittest.mock import patch

from tools import nsp_extract as nx


class Entry:
    def __init__(self, kind, pid=1, update=False):
        self.content_type = kind
        self.program_id = pid
        self.sections = [SimpleNamespace(idx=1, patch=update)]
        self.control = None
        self.version = -1


class PackageTests(unittest.TestCase):
    def test_combined(self):
        base, update = Entry(0), Entry(0, update=True)
        old, new = Entry(2), Entry(2)
        dlc = Entry(5, 2)
        entries = [dlc, update, old, base, new, Entry(5, 2), Entry(0, 3)]
        ncas = [(f'{i:032x}.nca', n) for i, n in enumerate(entries)]
        # A patch manifest referencing the new program and its matching control.
        data = bytearray(0x20 + 0x18 + 2 * 0x38)
        struct.pack_into('<IBxHH', data, 8, 393216, 0x81, 0x18, 2)
        for i, index in enumerate((1, 4)):
            data[0x38 + i * 0x38 + 0x2f] = index
        section = SimpleNamespace(read=lambda off, size: data[off:off + size], data_off=0)
        with patch.object(nx, 'pfs0_entries', return_value=[('patch.cnmt', 0, len(data))]):
            nx.link_programs(ncas, [SimpleNamespace(sections=[section])])
        self.assertEqual(update.version, 393216)
        self.assertEqual(nx.select_content(ncas, [1, 2]), {update, new, dlc})
        self.assertEqual(nx.select_content(ncas[::-1], [1]), {update, new})
        self.assertEqual(nx.select_content(ncas, [2]), {dlc})
        self.assertIs(nx.base_romfs(ncas, update, 1), base.sections[0])

    def test_separate_packages_without_metadata(self):
        base, update, control = Entry(0), Entry(0, update=True), Entry(2)
        self.assertEqual(nx.select_content([('base', base)], None), {base})
        patch_ncas = [('update', update), ('control', control)]
        self.assertEqual(nx.select_content(patch_ncas, None), {update, control})
        self.assertIs(nx.base_romfs([('base', base)], update, 1), base.sections[0])
        with self.assertRaisesRegex(SystemExit, 'matching base'):
            nx.base_romfs(patch_ncas + [('other', Entry(0, 2))], update, 1)
        with self.assertRaisesRegex(SystemExit, 'missing'):
            nx.select_content(patch_ncas, [2])

    def test_latest_patch_wins(self):
        older, newer = Entry(0, update=True), Entry(0, update=True)
        older.version, newer.version = 1, 2
        ncas = [('new', newer), ('old', older), ('base', Entry(0))]
        self.assertEqual(nx.select_content(ncas, None), {newer})

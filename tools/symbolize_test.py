# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for tools/symbolize.py that do not need a PDB, llvm-symbolizer, or the game."""
import importlib.util
import unittest
from pathlib import Path


def load_symbolize():
    path = Path(__file__).with_name("symbolize.py")
    spec = importlib.util.spec_from_file_location("symbolize", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class SymbolizeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_symbolize()

    def rva(self, line):
        match = self.mod.FRAME.search(line)
        self.assertIsNotNone(match, line)
        return self.mod.lookup_rva(line, match)

    def test_fault_frame_is_not_shifted(self):
        self.assertEqual(self.rva("  #0 fefw_rt.dll+0x100"), 0x100)
        self.assertEqual(self.rva("  in fefw_rt.dll+0x100 (foo+0x0) recompiled f_7100+0x0 entry 0x1"), 0x100)

    def test_return_address_steps_back_one_byte(self):
        self.assertEqual(self.rva("  #1 fefw_rt.dll+0x100"), 0xFF)
        self.assertEqual(self.rva("  #12 fefw_rt.dll+0x20"), 0x1F)
        # Reports from before frames were numbered have no #0, so they stay return addresses.
        self.assertEqual(self.rva("  fefw_rt.dll+0x20"), 0x1F)

    def test_zero_rva_does_not_wrap(self):
        self.assertEqual(self.rva("  #1 fefw_rt.dll+0x0"), 0)
        self.assertEqual(self.rva("  #0 fefw_rt.dll+0x0"), 0)

    def test_recompiled_address_is_not_a_dll_frame(self):
        line = "  #0 fefw.exe+0x10 recompiled f_7100abc0+0x10 entry 0x7ff60000"
        self.assertIsNone(self.mod.FRAME.search(line))

    def test_describe_and_short_path(self):
        mod = self.mod
        self.assertEqual(mod.describe([("??", "", 0)]), "")
        named = mod.describe([("nxrt::crash_filter", r"D:\src\fefw-recomp\runtime\src\diag\crash.cpp", 12),
                              ("nxrt::emit", "runtime/src/diag/crash.cpp", 40)])
        self.assertEqual(named, "nxrt::crash_filter runtime/src/diag/crash.cpp:12 <- nxrt::emit runtime/src/diag/crash.cpp:40")
        self.assertEqual(mod.short_path("runtime/src/diag/crash.cpp"), "runtime/src/diag/crash.cpp")


if __name__ == "__main__":
    unittest.main()

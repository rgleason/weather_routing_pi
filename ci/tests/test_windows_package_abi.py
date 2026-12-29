"""Publication must distinguish DLL runtimes sharing the msvc-64 label."""
import importlib.util
from pathlib import Path
import unittest

from windows_pe_fixture import pe_image

spec = importlib.util.spec_from_file_location(
    "windows_package", Path(__file__).parents[1] / "windows_package_abi.py")
abi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(abi)


class WindowsPackageAbi(unittest.TestCase):
    def test_x64_packages_must_exclusively_use_wx34(self):
        abi.validate(pe_image("34"), "windows-x64")
        for family in ("32", "334", "33", "35"):
            with self.subTest(family=family), self.assertRaisesRegex(ValueError, "wxWidgets ABI"):
                abi.validate(pe_image(family), "windows-x64")
        with self.assertRaisesRegex(ValueError, "wxWidgets ABI"):
            abi.validate(pe_image("34").replace(b"wxbase34", b"wxbase32"), "windows-x64")

    def test_x86_binary_cannot_be_published_as_x64(self):
        with self.assertRaisesRegex(ValueError, "AMD64"):
            abi.validate(pe_image(machine=0x14c), "windows-x64")

    def test_malformed_or_truncated_binaries_fail_closed(self):
        for data in (b"fixture", pe_image()[:300], pe_image()[:670]):
            with self.subTest(length=len(data)), self.assertRaises(ValueError):
                abi.validate(data, "windows-x64")


if __name__ == "__main__":
    unittest.main()

"""Reject a Windows plugin linked to the other host's wxWidgets ABI."""
import importlib.util
from pathlib import Path
import unittest

spec = importlib.util.spec_from_file_location(
    'windows_sdk', Path(__file__).parents[1] / 'circleci-build-windows64.py')
sdk = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sdk)


class WindowsWxAbi(unittest.TestCase):
    def test_x64_runtime_is_pinned_to_wx34(self):
        self.assertEqual(sdk.WX_VERSION, '3.4.0')
        sdk.validate_wx_dependencies(['wxbase34u_vc14x_x64.dll', 'wxbase34u_net_vc14x_x64.dll',
                                      'wxmsw34u_core_vc14x_x64.dll'])
        for wrong in ('32u', '334u', '34ud'):
            with self.subTest(wrong=wrong), self.assertRaisesRegex(RuntimeError, 'ABI dependency'):
                sdk.validate_wx_dependencies([f'wxmsw{wrong}_core_vc14x_x64.dll'])
        with self.assertRaisesRegex(RuntimeError, 'No wxWidgets imports'):
            sdk.validate_wx_dependencies([])

    def test_dumpbin_symbols_remain_associated_with_their_runtime(self):
        imports = sdk.imported_symbols('''
    opencpn.exe
        123 ?GetRoute_Plugin@@signature
    wxmsw34u_core_vc14x_x64.dll
        456 ??0wxWindow@@signature
    KERNEL32.dll
        789 GetLastError
''')
        self.assertEqual(imports['opencpn.exe'], ['?GetRoute_Plugin@@signature'])
        self.assertEqual(imports['wxmsw34u_core_vc14x_x64.dll'], ['??0wxWindow@@signature'])
        self.assertEqual(imports['kernel32.dll'], [])

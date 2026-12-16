"""A stuck private display must not change the result of the GUI probe."""
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import call, patch

spec = importlib.util.spec_from_file_location(
    'installed_host', Path(__file__).resolve().parents[1] / 'test-installed-host.py')
host = importlib.util.module_from_spec(spec)
spec.loader.exec_module(host)


@unittest.skipUnless(sys.platform == 'linux', 'Only Linux uses Xvfb')
class PrivateDisplay(unittest.TestCase):
    def test_hung_display_preserves_probe_exit_code(self):
        for code in (0, 7):
            with self.subTest(code=code), tempfile.TemporaryDirectory() as tmp, \
                    patch.object(host.subprocess, 'Popen') as start:
                server = start.return_value

                def launch(args, **kwargs):
                    os.write(kwargs['pass_fds'][0], b'42\n')
                    return server

                start.side_effect = launch
                server.wait.side_effect = [subprocess.TimeoutExpired('Xvfb', 5), -9]
                with self.assertRaises(SystemExit) as result:
                    with host.display({}, Path(tmp)) as env:
                        self.assertEqual(env['DISPLAY'], ':42')
                        raise SystemExit(code)
                self.assertEqual(result.exception.code, code)
                self.assertEqual(server.method_calls, [
                    call.terminate(), call.wait(timeout=5), call.kill(), call.wait(timeout=5)])

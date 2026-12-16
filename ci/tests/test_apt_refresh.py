"""Exercise the CI index retry budget without contacting a real mirror."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


@unittest.skipUnless(sys.platform == 'linux', 'Linux container builds only')
class AptRefresh(unittest.TestCase):
    def test_retry_bound_and_failure_propagation(self):
        script = Path(__file__).resolve().parents[1] / 'install-debian-build-deps.sh'
        for failures in range(4):
            with self.subTest(failures=failures), tempfile.TemporaryDirectory() as tmp:
                apt = Path(tmp, 'apt-get')
                apt.write_text("""#!/bin/sh
echo "$*" >> calls
test "$(wc -l < calls)" -gt "$FAILURES"
""")
                apt.chmod(0o755)
                sleep = Path(tmp, 'sleep')
                sleep.write_text('#!/bin/sh\nexit 0\n')
                sleep.chmod(0o755)
                env = dict(os.environ, PATH=tmp + ':/usr/bin:/bin', FAILURES=str(failures))
                result = subprocess.run(['/bin/sh', script, '--refresh-only'], cwd=tmp, env=env)
                self.assertEqual(result.returncode == 0, failures < 3)
                calls = Path(tmp, 'calls').read_text().splitlines()
                self.assertEqual(len(calls), min(3, failures + 1))
                for args in calls:
                    self.assertIn('APT::Update::Error-Mode=any', args)
                    self.assertTrue(args.endswith(' update'))

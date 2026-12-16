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

    def test_package_retry_waits_and_refreshes_before_each_attempt(self):
        script = Path(__file__).resolve().parents[1] / 'install-debian-build-deps.sh'
        for failures in range(4):
            with self.subTest(failures=failures), tempfile.TemporaryDirectory() as tmp:
                apt = Path(tmp, 'apt-get')
                apt.write_text("""#!/bin/sh
case "$*" in
  *' update') echo update >> calls ;;
  'install -y --no-install-recommends ca-certificates')
    echo install >> calls
    test "$(grep -c install calls)" -gt "$FAILURES" ;;
  *) exit 2 ;;
esac
""")
                apt.chmod(0o755)
                sleep = Path(tmp, 'sleep')
                sleep.write_text('#!/bin/sh\necho "wait $1" >> calls\n')
                sleep.chmod(0o755)
                env = dict(os.environ, PATH=tmp + ':/usr/bin:/bin', FAILURES=str(failures))
                result = subprocess.run(
                    ['/bin/sh', script, '--refresh-and-install',
                     '--no-install-recommends', 'ca-certificates'],
                    cwd=tmp, env=env, capture_output=True)
                self.assertEqual(result.returncode == 0, failures < 3)
                expected = ['update', 'install']
                for delay in [30, 90][:failures]:
                    expected.extend([f'wait {delay}', 'update', 'install'])
                self.assertEqual(Path(tmp, 'calls').read_text().splitlines(), expected)

    def test_machine_install_preserves_options_and_requires_a_good_refresh(self):
        script = Path(__file__).resolve().parents[1] / 'install-debian-build-deps.sh'
        with tempfile.TemporaryDirectory() as tmp:
            apt = Path(tmp, 'apt-get')
            apt.write_text("""#!/bin/sh
echo "$*" >> calls
exit 100
""")
            apt.chmod(0o755)
            sleep = Path(tmp, 'sleep')
            sleep.write_text('#!/bin/sh\nexit 0\n')
            sleep.chmod(0o755)
            env = dict(os.environ, PATH=tmp + ':/usr/bin:/bin')
            result = subprocess.run(
                ['/bin/sh', script, '--install-only', '--reinstall', 'ca-certificates'],
                cwd=tmp, env=env, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            calls = Path(tmp, 'calls').read_text().splitlines()
            self.assertEqual(calls[0], 'install -y --reinstall ca-certificates')
            self.assertEqual(len(calls), 4)
            self.assertTrue(all(args.endswith(' update') for args in calls[1:]))

    def test_circleci_and_flatpak_use_shared_retry_policy(self):
        root = Path(__file__).resolve().parents[2]
        for path in ['.circleci/config.yml', 'ci/circleci-build-flatpak.sh']:
            text = (root / path).read_text()
            self.assertIn('install-debian-build-deps.sh', text)
            self.assertNotRegex(text, r'sudo apt(?:-get)? (?:update|install)\b')

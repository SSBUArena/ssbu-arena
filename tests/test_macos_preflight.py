"""Source-only preflight regression tests; OS probes are stand-ins (native Homebrew may be checked if installed).

Run: python3 tests/test_macos_preflight.py
No dependencies, downloads, game files, or native macOS runtime needed.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BASH = shutil.which("bash")


@unittest.skipUnless(BASH and os.name == "posix", "requires bash on POSIX")
class MacPreflightTests(unittest.TestCase):
    def run_probe(self, **overrides):
        defaults = {
            "MOCK_OS": "Darwin",
            "MOCK_ARCH": "arm64",
            "MOCK_ARM64": "1",
            "MOCK_VERSION": "14.4",
            "MOCK_COMPILER": "0",
            "MOCK_MEMORY": "17179869184",
            "MOCK_DISK": "70",
        }
        defaults.update(overrides)
        commands = {
            "uname": 'case "$1" in -s) echo "$MOCK_OS";; -m) echo "$MOCK_ARCH";; esac',
            "sysctl": 'case "$2" in hw.optional.arm64) echo "$MOCK_ARM64";; hw.memsize) echo "$MOCK_MEMORY";; esac',
            "sw_vers": 'echo "$MOCK_VERSION"',
            "xcode-select": 'exit "$MOCK_COMPILER"',
            "xcrun": 'exit "$MOCK_COMPILER"',
            "brew": 'echo /opt/homebrew',
            "df": 'printf "Filesystem Size Used Avail Capacity Mounted\\nmock 100 30 %s 30%% /\\n" "$MOCK_DISK"',
        }
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            for name, body in commands.items():
                command = path / name
                command.write_text("#!/bin/sh\n" + body + "\n")
                command.chmod(0o755)
            env = dict(os.environ, **defaults)
            env["PATH"] = str(path) + os.pathsep + os.defpath
            return subprocess.run(
                [BASH, str(ROOT / "scripts/macos/preflight.sh")],
                cwd=path, env=env, text=True, stdout=subprocess.PIPE,
                stderr=subprocess.PIPE, timeout=30,
            )

    def test_minimum_supported_version(self):
        result = self.run_probe()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("OK   macOS 14.4", result.stdout)

    def test_modern_macos(self):
        result = self.run_probe(MOCK_VERSION="26.5.1")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_missing_minor_is_zero(self):
        result = self.run_probe(MOCK_VERSION="14")
        self.assertEqual(result.returncode, 1)
        self.assertIn("14.4 or newer is required (found 14)", result.stdout)
        result = self.run_probe(MOCK_VERSION="15")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_old_and_unreadable_versions(self):
        for version in ("14.3.1", "13.7", "", "14.x", "14."):
            with self.subTest(version=version):
                result = self.run_probe(MOCK_VERSION=version)
                self.assertEqual(result.returncode, 1)

    def test_rosetta(self):
        result = self.run_probe(MOCK_ARCH="x86_64")
        self.assertEqual(result.returncode, 1)
        self.assertIn("Rosetta", result.stdout)

    def test_non_apple_silicon(self):
        result = self.run_probe(MOCK_ARCH="x86_64", MOCK_ARM64="0")
        self.assertEqual(result.returncode, 1)
        self.assertIn("Apple Silicon is required", result.stdout)

    def test_missing_compiler(self):
        result = self.run_probe(MOCK_COMPILER="1")
        self.assertEqual(result.returncode, 1)
        self.assertIn("compiler not available", result.stdout)

    def test_low_resources_warn_without_failing(self):
        result = self.run_probe(MOCK_MEMORY="8589934592", MOCK_DISK="20")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("WARN 8 GiB memory", result.stdout)
        self.assertIn("WARN 20 GiB free disk", result.stdout)

    def test_non_mac_fails_early(self):
        result = self.run_probe(MOCK_OS="Linux")
        self.assertEqual(result.returncode, 1)
        self.assertIn("requires macOS", result.stdout)
        self.assertNotIn("Homebrew", result.stdout)


if __name__ == "__main__":
    unittest.main()

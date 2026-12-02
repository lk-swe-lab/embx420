"""Check real empty-host and catalog demonstration output."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class CatalogDemo(unittest.TestCase):
    def check_demo(self, catalog=None):
        with tempfile.TemporaryDirectory(prefix="catalog-demo-test-") as folder:
            base = Path(folder)
            output = base / "capture"
            output.mkdir()
            options = ["--catalog", catalog] if catalog else []
            env = dict(os.environ, TMPDIR=folder)
            if catalog:
                # Explicit selection must not need Make for path discovery.
                env["PATH"] = "/nonexistent"
            result = subprocess.run(
                [sys.executable, str(ROOT / "demo/catalog-demo.py"),
                 "--output-dir", str(output), *options],
                cwd=base,
                env=env, capture_output=True,
                text=True, timeout=30,
            )
            record = json.loads((output / "catalog-demo.json").read_text())
            self.assertEqual(result.returncode, 0, record.get("error"))
            self.assertEqual(record["status"], "PASS")
            self.assertTrue(record["cleanup_verified"])
            labels = {entry["label"] for entry in record["events"]}
            self.assertTrue({"available", "empty", "selected", "live",
                             "installed-not-loaded", "host-only"} <= labels)
            self.assertEqual(sorted(p.name for p in base.iterdir()), ["capture"])
            if catalog is None:
                catalog = subprocess.check_output(
                    ["make", "--no-print-directory", "-s", "catalog-path"],
                    cwd=ROOT, text=True, timeout=10).rstrip("\n")
            self.assertEqual(record["events"][0]["argv"][2], catalog)

    def test_default_demo_from_unrelated_directory(self):
        self.check_demo()

    def test_explicit_catalog(self):
        catalog = os.environ.get("AISHELL_TEST_CATALOG")
        if not catalog:
            catalog = subprocess.check_output(
                ["make", "--no-print-directory", "-s", "catalog-path"],
                cwd=ROOT, text=True, timeout=10).rstrip("\n")
        self.check_demo(catalog)


if __name__ == "__main__":
    unittest.main()

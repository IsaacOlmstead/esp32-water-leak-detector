import hashlib
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from release import (
    create_release_assets,
    public_key_pem,
    ReleaseError,
    signed_payload,
    trusted_public_key_pem,
    version_from_tag,
)


class ReleasePipelineTests(unittest.TestCase):
    def test_tag_is_converted_to_firmware_version(self):
        self.assertEqual(version_from_tag("v1.2.3"), "1.2.3")
        with self.assertRaises(ReleaseError):
            version_from_tag("v1.2")

    def test_signed_assets_use_firmware_manifest_contract(self):
        with tempfile.TemporaryDirectory(prefix="water-release-test-") as folder:
            root = Path(folder)
            private_key = root / "test-private.pem"
            firmware = root / "firmware.bin"
            output = root / "assets"
            firmware.write_bytes(b"firmware_version\":\"1.2.3\"\x00test image")
            subprocess.run(
                [
                    "openssl",
                    "ecparam",
                    "-name",
                    "prime256v1",
                    "-genkey",
                    "-noout",
                    "-out",
                    str(private_key),
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            trusted_key = root / "trusted-public.pem"
            trusted_key.write_bytes(public_key_pem(private_key))

            firmware_asset, manifest_asset = create_release_assets(
                "v1.2.3", firmware, private_key, output, trusted_key
            )

            payload = signed_payload(
                "1.2.3",
                firmware.stat().st_size,
                hashlib.sha256(firmware.read_bytes()).hexdigest(),
            )
            expected_payload = (
                "version=1.2.3\n"
                "board_name=esp32-c3-supermini\n"
                "firmware_filename=esp32-c3-supermini.bin\n"
                f"size={firmware.stat().st_size}\n"
                f"sha256={hashlib.sha256(firmware.read_bytes()).hexdigest()}"
            ).encode("ascii")
            self.assertEqual(payload, expected_payload)
            manifest = manifest_asset.read_bytes()
            lines = manifest.decode("ascii").splitlines()
            self.assertEqual(
                [line.split("=", 1)[0] for line in lines],
                [
                    "version",
                    "board_name",
                    "firmware_filename",
                    "size",
                    "sha256",
                    "signature",
                ],
            )
            self.assertEqual(manifest[:-1].rsplit(b"\nsignature=", 1)[0], payload)
            self.assertRegex(lines[-1], r"^signature=(?:[0-9a-f]{2})+$")
            self.assertEqual(firmware_asset.name, "esp32-c3-supermini.bin")
            self.assertEqual(
                manifest_asset.name, "esp32-c3-supermini.manifest"
            )
            self.assertEqual(firmware_asset.read_bytes(), firmware.read_bytes())

            other_key = root / "other-private.pem"
            subprocess.run(
                [
                    "openssl",
                    "ecparam",
                    "-name",
                    "prime256v1",
                    "-genkey",
                    "-noout",
                    "-out",
                    str(other_key),
                ],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            wrong_trust = root / "wrong-trust.pem"
            wrong_trust.write_bytes(public_key_pem(other_key))
            rejected_output = root / "rejected"
            with self.assertRaises(ReleaseError):
                create_release_assets(
                    "v1.2.3", firmware, private_key, rejected_output, wrong_trust
                )
            self.assertFalse(rejected_output.exists())

    def test_tracked_trust_key_preserves_url_and_compiles(self):
        project = Path(__file__).resolve().parents[1]
        trust_header = project / "include" / "ota_trust.example.h"
        trusted = trusted_public_key_pem(trust_header)
        self.assertIn(b"-----BEGIN PUBLIC KEY-----", trusted)
        self.assertIn(b"-----END PUBLIC KEY-----", trusted)

        text = trust_header.read_text(encoding="utf-8")
        url = re.search(
            r'WATER_OTA_MANIFEST_URL\s+\\?\s*"(https://[^"]+)"', text
        ).group(1)
        self.assertEqual(
            url,
            "https://github.com/IsaacOlmstead/esp32-water-leak-detector/"
            "releases/latest/download/esp32-c3-supermini.manifest",
        )
        subprocess.run(
            [
                "c++",
                "-std=c++17",
                "-fsyntax-only",
                "-x",
                "c++",
                "-I",
                str(project / "include"),
                "-",
            ],
            input=(
                b'#include "ota_trust.example.h"\n'
                b'static_assert(sizeof(WATER_OTA_PUBLIC_KEY_PEM) > 1, "");\n'
            ),
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )


if __name__ == "__main__":
    unittest.main()

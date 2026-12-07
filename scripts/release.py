#!/usr/bin/env python3
import argparse
import ast
import hashlib
import re
import subprocess
import tempfile
from pathlib import Path

BOARD_NAME = "esp32-c3-supermini"
FIRMWARE_FILENAME = "esp32-c3-supermini.bin"
MANIFEST_FILENAME = "esp32-c3-supermini.manifest"
OTA_SLOT_BYTES = 0x1F0000
MAX_U64 = 0xFFFFFFFFFFFFFFFF
DEFAULT_PRIVATE_KEY = (
    Path.home() / ".config/water-monitor-keys/ota-signing-private.pem"
)
DEFAULT_TRUSTED_KEY = (
    Path("include/ota_trust.h")
    if Path("include/ota_trust.h").is_file()
    else Path("include/ota_trust.example.h")
)


class ReleaseError(Exception):
    pass


def version_from_tag(tag):
    match = re.fullmatch(
        r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)", tag
    )
    if not match:
        raise ReleaseError("tag must be vMAJOR.MINOR.PATCH using numeric components")
    if any(
        len(component) > 20 or int(component) > MAX_U64
        for component in match.groups()
    ):
        raise ReleaseError("tag version component exceeds the firmware limit")
    return tag[1:]


def signed_payload(version, firmware_size, firmware_sha256):
    return (
        f"version={version}\n"
        f"board_name={BOARD_NAME}\n"
        f"firmware_filename={FIRMWARE_FILENAME}\n"
        f"size={firmware_size}\n"
        f"sha256={firmware_sha256}"
    ).encode("ascii")


def run_openssl(arguments, input_data=None):
    try:
        result = subprocess.run(
            ["openssl", *map(str, arguments)],
            input=input_data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
    except OSError as error:
        raise ReleaseError("could not run OpenSSL") from error
    if result.returncode != 0:
        raise ReleaseError(f"OpenSSL {arguments[0]} operation failed")
    return result.stdout


def public_key_pem(private_key):
    key_path = Path(private_key)
    if not key_path.is_file():
        raise ReleaseError(f"private signing key not found: {key_path}")

    public_pem = run_openssl(
        ["pkey", "-in", key_path, "-passin", "pass:", "-pubout"]
    )
    validate_public_key(public_pem)
    return public_pem


def validate_public_key(public_pem):
    key_details = run_openssl(
        ["pkey", "-pubin", "-text", "-noout"], input_data=public_pem
    )
    if b"ASN1 OID: prime256v1" not in key_details and b"NIST CURVE: P-256" not in key_details:
        raise ReleaseError("OTA public key must use the ECDSA P-256 curve")


def sign_payload(payload, private_key):
    return run_openssl(
        [
            "dgst",
            "-sha256",
            "-sign",
            Path(private_key),
            "-passin",
            "pass:",
        ],
        input_data=payload,
    )


def verify_signature(payload, signature, public_pem):
    with tempfile.TemporaryDirectory(prefix="water-ota-verify-") as directory:
        public_path = Path(directory) / "public.pem"
        signature_path = Path(directory) / "signature.der"
        public_path.write_bytes(public_pem)
        signature_path.write_bytes(signature)
        run_openssl(
            [
                "dgst",
                "-sha256",
                "-verify",
                public_path,
                "-signature",
                signature_path,
            ],
            input_data=payload,
        )


def trusted_public_key_pem(path):
    source_path = Path(path)
    source = source_path.read_text(encoding="utf-8")
    if source.lstrip().startswith("-----BEGIN PUBLIC KEY-----"):
        public_pem = source.encode("ascii")
    else:
        lines = source.splitlines()
        start = next(
            (
                index
                for index, line in enumerate(lines)
                if re.match(
                    r"^\s*#define\s+WATER_OTA_PUBLIC_KEY_PEM\b", line
                )
            ),
            None,
        )
        if start is None:
            raise ReleaseError("trusted key file has no OTA public-key definition")

        macro_lines = []
        index = start
        while index < len(lines):
            line = lines[index].rstrip()
            continued = line.endswith("\\")
            macro_lines.append(line[:-1] if continued else line)
            if not continued:
                break
            index += 1
        else:
            raise ReleaseError("OTA public-key macro is incomplete")

        string_literals = re.findall(
            r'"((?:\\.|[^"\\])*)"', "\n".join(macro_lines)
        )
        try:
            public_pem = "".join(
                ast.literal_eval(f'"{literal}"')
                for literal in string_literals
            ).encode("ascii")
        except (SyntaxError, UnicodeEncodeError) as error:
            raise ReleaseError("OTA public-key macro is invalid") from error

    if (
        not public_pem.startswith(b"-----BEGIN PUBLIC KEY-----")
        or b"-----END PUBLIC KEY-----" not in public_pem
    ):
        raise ReleaseError("trusted OTA public key is missing or malformed")
    validate_public_key(public_pem)
    return public_pem


def validate_manifest(manifest, payload, signature):
    expected = payload + b"\nsignature=" + signature.hex().encode("ascii") + b"\n"
    if manifest != expected:
        raise ReleaseError("generated manifest does not match the signed payload")


def create_release_assets(
    tag, firmware_path, private_key, output_directory, trusted_key_path
):
    version = version_from_tag(tag)
    firmware = Path(firmware_path).read_bytes()
    if not firmware:
        raise ReleaseError("firmware binary is empty")
    if len(firmware) > OTA_SLOT_BYTES:
        raise ReleaseError("firmware binary exceeds the ESP32-C3 OTA slot")
    version_marker = f'firmware_version":"{version}"'.encode("ascii")
    if version_marker not in firmware:
        raise ReleaseError(
            "firmware binary does not embed the version derived from its tag"
        )

    firmware_hash = hashlib.sha256(firmware).hexdigest()
    payload = signed_payload(version, len(firmware), firmware_hash)
    public_pem = public_key_pem(private_key)
    trusted_pem = trusted_public_key_pem(trusted_key_path)
    if public_pem.strip() != trusted_pem.strip():
        raise ReleaseError(
            "signing key does not match the firmware's trusted OTA public key"
        )

    signature = sign_payload(payload, private_key)
    if not signature or len(signature) > 256:
        raise ReleaseError("OpenSSL returned an invalid-length ECDSA signature")

    verify_signature(payload, signature, trusted_pem)
    manifest = (
        payload
        + b"\nsignature="
        + signature.hex().encode("ascii")
        + b"\n"
    )
    validate_manifest(manifest, payload, signature)

    output_path = Path(output_directory)
    output_path.mkdir(parents=True, exist_ok=True)
    firmware_asset = output_path / FIRMWARE_FILENAME
    manifest_asset = output_path / MANIFEST_FILENAME
    firmware_asset.write_bytes(firmware)
    manifest_asset.write_bytes(manifest)
    return firmware_asset, manifest_asset


def main():
    parser = argparse.ArgumentParser(
        description="Build and validate signed OTA release assets."
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    version_parser = subparsers.add_parser(
        "version", help="validate a version tag and print its firmware version"
    )
    version_parser.add_argument("tag")

    package_parser = subparsers.add_parser(
        "package", help="create the firmware binary and signed manifest assets"
    )
    package_parser.add_argument("--tag", required=True)
    package_parser.add_argument("--firmware", required=True)
    package_parser.add_argument(
        "--private-key", default=str(DEFAULT_PRIVATE_KEY)
    )
    package_parser.add_argument(
        "--trusted-public-key", default=str(DEFAULT_TRUSTED_KEY)
    )
    package_parser.add_argument("--output-dir", default="release-assets")

    arguments = parser.parse_args()
    try:
        if arguments.command == "version":
            print(version_from_tag(arguments.tag))
        else:
            firmware_asset, manifest_asset = create_release_assets(
                arguments.tag,
                arguments.firmware,
                arguments.private_key,
                arguments.output_dir,
                arguments.trusted_public_key,
            )
            print(f"Generated {firmware_asset} and {manifest_asset}.")
    except (OSError, ReleaseError) as error:
        parser.exit(1, f"release error: {error}\n")


if __name__ == "__main__":
    main()

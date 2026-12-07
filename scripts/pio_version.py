import os
import re

Import("env")

version = os.environ.get("WATER_FIRMWARE_VERSION", "1.1.0")
if not re.fullmatch(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)",
                    version):
    raise RuntimeError("WATER_FIRMWARE_VERSION must be MAJOR.MINOR.PATCH")

parts = version.split(".")
if any(len(part) > 20 or int(part) > 0xFFFFFFFFFFFFFFFF for part in parts):
    raise RuntimeError("WATER_FIRMWARE_VERSION component is too large")

env.Append(CPPDEFINES=[("WATER_FIRMWARE_VERSION", f'\\"{version}\\"')])

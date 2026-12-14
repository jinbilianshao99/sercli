"""Check a staged install, not the build-tree executable. No UART required."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

cmake, build, version, *configuration = sys.argv[1:]
source = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="sercli install ") as tmp:
    root = Path(tmp)
    install = [cmake, "--install", build, "--prefix", tmp]
    if configuration and configuration[0]:
        install.extend(["--config", configuration[0]])
    env = os.environ.copy()
    env.pop("DESTDIR", None)
    env.pop("CMAKE_INSTALL_MODE", None)
    subprocess.run(install, check=True, env=env, timeout=20)

    exe = root / "bin/sercli"
    actual = subprocess.check_output([exe, "--version"], timeout=3).decode().strip()
    assert actual == "sercli " + version, actual
    examples = root / "share/sercli/examples"
    assert {p.name for p in examples.iterdir()} == {
        "capture.hex", "profile_health.json", "proto_spo2.json"}
    for p in examples.iterdir():
        assert p.read_bytes() == (source / "examples" / p.name).read_bytes()
    docs = root / "share/doc/sercli"
    for name in ["README.md", "使用手册.md", "third_party/LICENSE.nlohmann-json"]:
        assert (docs / Path(name).name).read_bytes() == (source / name).read_bytes()

    output = subprocess.check_output(
        [exe, "decode", "--proto", examples / "proto_spo2.json",
         "--from-hex-file", examples / "capture.hex", "--once", "--json"],
        cwd=root, timeout=3)
    frame = json.loads(output)
    assert frame["checksum_ok"] and frame["fields"]["spo2"] == 98

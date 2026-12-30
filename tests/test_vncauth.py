"""DES against OpenSSL, and the password file against tigervncpasswd."""
import os
import subprocess
import tempfile

from common import UNITS


def units(*args):
    return subprocess.run([UNITS, *args], capture_output=True, text=True, check=True).stdout


pairs = [(os.urandom(8), os.urandom(8)) for _ in range(150)]
got = units("des", *(data.hex() for pair in pairs for data in pair)).splitlines()
for (key, block), line in zip(pairs, got, strict=True):
    want = subprocess.run(["openssl", "enc", "-des-ecb", "-provider", "legacy", "-provider", "default", "-nopad",
                           "-K", key.hex()], input=block, capture_output=True, check=True).stdout
    assert line == want.hex() + " ok", (key, block, line)
with tempfile.TemporaryDirectory() as d:
    path = d + "/passwd"
    for word in ("secret12", "abc123", "\u00e9x"):
        data = subprocess.run(["tigervncpasswd", "-f"], input=word.encode() + b"\n", capture_output=True, check=True).stdout
        with open(path, "wb") as f:
            f.write(data)
        assert units("readpw", path) == word + "\n"
        os.unlink(path)
        units("writepw", path, word)
        with open(path, "rb") as f:
            assert f.read() == data[:8]
        assert os.stat(path).st_mode & 0o777 == 0o600
    with open(path, "wb") as f:
        f.write(b"short")
    assert "not a VNC password file" in units("readpw", path)
print("ok")

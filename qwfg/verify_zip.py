# SPDX-License-Identifier: MIT
"""Independent ZIP reader for test fixtures only. No runtime dependencies."""
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile, ZIP_STORED
import subprocess
import sys

with TemporaryDirectory() as tmp:
    logs = Path(tmp) / "session logs"
    subprocess.run([sys.argv[1], str(logs)], check=True)
    archives = list(logs.iterdir())
    assert len(archives) == 2
    counts = []
    for path in archives:
        assert path.suffix == ".zip"
        with ZipFile(path) as z:
            assert z.testzip() is None
            names = ["qwfg.log"]
            if len(z.namelist()) > 1:
                names += ["qwfg-phase.csv", "qwfg-trace.csv", "qwfg-content.csv"]
            assert z.namelist() == names
            counts.append(len(names))
            out = logs / path.stem
            z.extractall(out)
            for name in names:
                assert z.getinfo(name).compress_type == ZIP_STORED
                assert (out / name).read_bytes() == f"test,{name}\r\n".encode()
    assert sorted(counts) == [1, 4]
    print(sys.platform, "read, CRC and extraction passed")

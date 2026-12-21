"""Verify the 29 known findings with the same query and extraction for both headers."""
from collections import Counter
from pathlib import Path
from tempfile import TemporaryDirectory
from zipfile import ZipFile
import json
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
HEADER = Path("native/zoom-engine/third_party/miniaudio/miniaudio.h")
UNIT = ROOT / "native/zoom-engine/engine/comms/miniaudio_impl.cpp"
RULE = "cpp/integer-multiplication-cast-to-long"
QUERY = "codeql/cpp-queries:Likely Bugs/Arithmetic/IntMultToLong.ql"


def check_header(cli, source, label, expected):
    with TemporaryDirectory() as scratch:
        base = Path(scratch)
        tree = base / "source"
        header = tree / HEADER
        header.parent.mkdir(parents=True)
        shutil.copyfile(source, header)
        shutil.copyfile(UNIT, header.with_name(UNIT.name))
        db = base / "db"
        output = base / "result.sarif"
        subprocess.run([cli, "database", "create", db, "--language=cpp",
                        "--build-mode=none", "--source-root", tree], check=True)
        with ZipFile(db / "src.zip") as archive:
            entries = [name for name in archive.namelist() if name.endswith(HEADER.as_posix())]
            if len(entries) != 1 or archive.read(entries[0]) != header.read_bytes():
                raise RuntimeError(f"{label}: exact header not found in the source archive")
        subprocess.run([cli, "database", "analyze", db, QUERY,
                        "--format=sarifv2.1.0", "--output", output], check=True)
        run, = json.loads(output.read_text(encoding="utf-8"))["runs"]
        if RULE not in {rule["id"] for rule in run["tool"]["driver"]["rules"]}:
            raise RuntimeError(f"{label}: missing query evidence")
        found = Counter()
        for result in run["results"]:
            location = result["locations"][0]["physicalLocation"]
            if result["ruleId"] != RULE or not location["artifactLocation"]["uri"].endswith(HEADER.as_posix()):
                raise RuntimeError(f"{label}: unexpected result")
            region = location["region"]
            found[(region["startLine"], region["startColumn"])] += 1
        print(f"{label}: exact header archived, {found.total()} reports, {expected.total()} expected", flush=True)
        if found != expected:
            raise RuntimeError(f"{label}: result locations differ from the reviewed inventory")


if __name__ == "__main__":
    inventory = (ROOT / "docs/RECORDING-PROGRESS.md").read_text(encoding="utf-8")
    rows = re.findall(r"^\| #(\d+) \| (\d+), (\d+) \|", inventory, re.MULTILINE)
    if sorted(int(number) for number, _, _ in rows) != list(range(1, 30)):
        raise RuntimeError("Incomplete alert inventory")
    check_header(sys.argv[1], sys.argv[2], "Original", Counter((int(line), int(col)) for _, line, col in rows))
    check_header(sys.argv[1], ROOT / HEADER, "Candidate", Counter())

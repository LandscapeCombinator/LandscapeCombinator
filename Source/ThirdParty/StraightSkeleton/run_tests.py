import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent
TIMEOUT_SECONDS = 10
TOOLSETS = {16: "v142", 17: "v143", 18: "v145"}


def find_visual_studio():
    vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    output = subprocess.run(
        [vswhere, "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-format", "json"],
        capture_output=True, text=True, check=True,
    ).stdout
    installation = json.loads(output)[0]
    major = int(installation["installationVersion"].split(".")[0])
    return Path(installation["installationPath"]), TOOLSETS.get(major, "v143")


def build(visual_studio, toolset):
    msbuild = visual_studio / "MSBuild" / "Current" / "Bin" / "MSBuild.exe"
    result = subprocess.run(
        [msbuild, ROOT / "StraightSkeleton.sln", "/p:Configuration=Release", "/p:Platform=x64", f"/p:PlatformToolset={toolset}", "/m", "/nologo", "/v:minimal"],
        capture_output=True, text=True, encoding="oem", errors="replace",
    )
    if result.returncode != 0:
        print(result.stdout)
        sys.exit("Build failed")


def run(visual_studio, polygons):
    vstest = visual_studio / "Common7" / "IDE" / "Extensions" / "TestPlatform" / "vstest.console.exe"
    environment = dict(os.environ, VSLANG="1033")
    if polygons:
        environment["STRAIGHTSKELETON_POLYGONS"] = str(Path(polygons).resolve())
    start = time.perf_counter()
    process = subprocess.Popen(
        [vstest, ROOT / "x64" / "Release" / "Tests.dll", "/Platform:x64"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace", env=environment,
    )
    try:
        output, _ = process.communicate(timeout=TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        subprocess.run(["taskkill", "/T", "/F", "/PID", str(process.pid)], capture_output=True)
        sys.exit(f"Tests timed out after {TIMEOUT_SECONDS} s")
    elapsed = time.perf_counter() - start
    for line in output.splitlines():
        if line.strip().startswith(("Failed ", "Assert failed", "Total tests", "Passed:", "Failed:", "Test Run", "The active test run")):
            print(line)
    print(f"Tests ran in {elapsed:.1f} s")
    return process.returncode


def main():
    parser = argparse.ArgumentParser(description="Build the StraightSkeleton tests and run them with a 10 s timeout.")
    parser.add_argument("--polygons", help="text file with one polygon per line (id count x1 y1 x2 y2 ...) to validate")
    arguments = parser.parse_args()
    visual_studio, toolset = find_visual_studio()
    build(visual_studio, toolset)
    sys.exit(run(visual_studio, arguments.polygons))


if __name__ == "__main__":
    main()

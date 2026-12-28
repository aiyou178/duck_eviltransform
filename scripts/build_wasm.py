"""Build DuckDB-Wasm side modules (wasm_eh and wasm_threads) for eviltransform."""

import argparse
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PLATFORMS = ("wasm_eh", "wasm_threads")


def require_tool(name):
    path = shutil.which(name)
    if not path:
        raise SystemExit(f"{name} is not in PATH; activate Emscripten 6.0.9 before building DuckDB-Wasm.")
    return path


def configure(platform, version):
    require_tool("em++")
    require_tool("emcmake")
    configure_dir = ROOT / "configure"
    configure_dir.mkdir(parents=True, exist_ok=True)
    (configure_dir / "platform.txt").write_text(f"{platform}\n", encoding="utf-8")
    (configure_dir / "extension_version.txt").write_text(f"{version}\n", encoding="utf-8")


def build(platform, version):
    require_tool("em++")
    require_tool("emcmake")
    require_tool("cmake")

    build_root = ROOT / "build" / platform
    cmake_dir = build_root / "cmake"
    build_root.mkdir(parents=True, exist_ok=True)

    cmake_cmd = [
        "emcmake",
        "cmake",
        "-S",
        str(ROOT),
        "-B",
        str(cmake_dir),
        "-DCMAKE_BUILD_TYPE=Release",
        "-DDUCKDB_WASM_EXTENSION=ON",
        f"-DDUCKDB_PLATFORM={platform}",
        f"-DPython3_EXECUTABLE={sys.executable}",
    ]
    if shutil.which("ninja"):
        cmake_cmd.extend(["-G", "Ninja"])
    subprocess.run(cmake_cmd, cwd=ROOT, check=True)
    subprocess.run(["cmake", "--build", str(cmake_dir), "--parallel"], cwd=ROOT, check=True)

    archive = cmake_dir / "libeviltransform.a"
    if not archive.is_file():
        raise FileNotFoundError(f"Expected static archive was not produced: {archive}")

    link_flags = [
        "-O3",
        "-fwasm-exceptions",
        "-sSIDE_MODULE=2",
        "-sEXPORTED_FUNCTIONS=_eviltransform_init_c_api",
    ]
    if platform == "wasm_threads":
        link_flags.extend(["-pthread", "-sSHARED_MEMORY=1"])

    published_dir = build_root / "extension" / "eviltransform"
    published_dir.mkdir(parents=True, exist_ok=True)
    binary_name = "eviltransform.duckdb_extension.wasm"

    with tempfile.TemporaryDirectory(dir=build_root) as tmp:
        raw_module = Path(tmp) / "eviltransform.no_metadata.wasm"
        subprocess.run(["em++", str(archive), "-o", str(raw_module), *link_flags], cwd=ROOT, check=True)
        packaged = Path(tmp) / binary_name
        subprocess.run(
            [
                sys.executable,
                str(ROOT / "scripts" / "append_metadata.py"),
                str(raw_module),
                str(packaged),
                platform,
                version,
            ],
            cwd=ROOT,
            check=True,
        )
        published_tmp = published_dir / f".{binary_name}.tmp"
        shutil.copyfile(packaged, published_tmp)
        published_tmp.replace(published_dir / binary_name)
        top_tmp = build_root / f".{binary_name}.tmp"
        shutil.copyfile(packaged, top_tmp)
        top_tmp.replace(build_root / binary_name)

    print(published_dir / binary_name, flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("configure", "build"))
    parser.add_argument("--platform", choices=PLATFORMS, required=True)
    parser.add_argument("--version", default="0.2.1")
    args = parser.parse_args()
    if args.action == "configure":
        configure(args.platform, args.version)
    else:
        build(args.platform, args.version)


if __name__ == "__main__":
    main()

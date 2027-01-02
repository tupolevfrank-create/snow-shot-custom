#!/usr/bin/env python3
"""Prepare pure-local offline ONNX models for Snow Shot LaTeX & Complex Table recognition.

Downloads:
  1. ONNX Runtime shared library (onnxruntime.dll / libonnxruntime.dylib)
  2. Offline Formula -> LaTeX ONNX model (Pix2Text-MFR 1.5 encoder/decoder + tokenizer.json)
  3. Offline Complex Table structure ONNX model (SLANet_plus + table_structure_dict_ch.txt)

Uses only the Python 3 standard library (no pip install required).
Supports --mirror hf-mirror for fast downloads in mainland China.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import platform
import shutil
import sys
import tarfile
import tempfile
import urllib.request
import zipfile


ORT_VERSION = "1.20.1"


def default_target_dir() -> Path:
    env_dir = os.environ.get("SNOW_SHOT_OFFLINE_MODELS_DIR", "").strip()
    if env_dir:
        return Path(env_dir)
    if sys.platform == "win32":
        local_app_data = os.environ.get("LOCALAPPDATA") or os.environ.get("APPDATA")
        if local_app_data:
            return Path(local_app_data) / "Snow Shot" / "offline_models"
    if sys.platform == "darwin":
        return Path.home() / "Library" / "Application Support" / "Snow Shot" / "offline_models"
    return Path.home() / ".local" / "share" / "Snow Shot" / "offline_models"


def download_file(url: str, destination: Path) -> None:
    destination.parent.mkdir(parents=True, exist_ok=True)
    print(f"[download] {url} -> {destination}")
    req = urllib.request.Request(url, headers={"User-Agent": "SnowShot-OfflineModelSetup/1.0"})
    with urllib.request.urlopen(req, timeout=120) as resp:
        total = int(resp.headers.get("Content-Length") or 0)
        received = 0
        tmp = destination.with_suffix(destination.suffix + ".part")
        with tmp.open("wb") as out:
            while True:
                chunk = resp.read(256 * 1024)
                if not chunk:
                    break
                out.write(chunk)
                received += len(chunk)
                if total > 0:
                    pct = received * 100 // total
                    print(f"\r  {received / (1024 * 1024):.1f} / {total / (1024 * 1024):.1f} MiB ({pct}%)", end="", flush=True)
        if total > 0:
            print()
        tmp.replace(destination)


def install_onnxruntime(target_root: Path) -> None:
    machine = platform.machine().lower()
    if sys.platform == "win32":
        arch = "arm64" if "arm" in machine or "aarch64" in machine else "x64"
        archive_name = f"onnxruntime-win-{arch}-{ORT_VERSION}.zip"
        lib_name = "onnxruntime.dll"
    elif sys.platform == "darwin":
        arch = "arm64" if "arm" in machine or "aarch64" in machine else "x86_64"
        archive_name = f"onnxruntime-osx-{arch}-{ORT_VERSION}.tgz"
        lib_name = "libonnxruntime.dylib"
    else:
        arch = "aarch64" if "arm" in machine or "aarch64" in machine else "x64"
        archive_name = f"onnxruntime-linux-{arch}-{ORT_VERSION}.tgz"
        lib_name = "libonnxruntime.so"

    output_lib = target_root / "runtime" / lib_name
    if output_lib.exists():
        print(f"[skip] ONNX Runtime already present: {output_lib}")
        return

    url = (
        f"https://github.com/microsoft/onnxruntime/releases/download/"
        f"v{ORT_VERSION}/{archive_name}"
    )
    with tempfile.TemporaryDirectory(prefix="snowshot-ort-") as tmp_dir:
        archive_path = Path(tmp_dir) / archive_name
        download_file(url, archive_path)
        output_lib.parent.mkdir(parents=True, exist_ok=True)
        if archive_name.endswith(".zip"):
            with zipfile.ZipFile(archive_path) as zf:
                for member in zf.namelist():
                    if member.endswith(f"/lib/{lib_name}"):
                        with zf.open(member) as src, output_lib.open("wb") as dst:
                            shutil.copyfileobj(src, dst)
                        print(f"[ok] Installed {output_lib}")
                        return
        else:
            with tarfile.open(archive_path, "r:gz") as tf:
                for member in tf.getmembers():
                    if member.name.endswith(f"/lib/{lib_name}") and member.isfile():
                        src = tf.extractfile(member)
                        if src is not None:
                            with src, output_lib.open("wb") as dst:
                                shutil.copyfileobj(src, dst)
                            print(f"[ok] Installed {output_lib}")
                            return
    raise RuntimeError(f"Could not locate {lib_name} inside {archive_name}")


def install_latex_model(target_root: Path, hf_endpoint: str) -> None:
    latex_dir = target_root / "latex"
    latex_dir.mkdir(parents=True, exist_ok=True)
    repo = "breezedeus/pix2text-mfr-1.5"
    files = [
        ("encoder_model.onnx", "encoder_model.onnx"),
        ("decoder_model.onnx", "decoder_model.onnx"),
        ("tokenizer.json", "tokenizer.json"),
    ]
    for remote_name, local_name in files:
        dest = latex_dir / local_name
        if dest.exists():
            print(f"[skip] Already present: {dest}")
            continue
        url = f"{hf_endpoint.rstrip('/')}/{repo}/resolve/main/{remote_name}"
        download_file(url, dest)

    # Write canonical model_config.json for Pix2Text-MFR 1.5 (384x384 TrOCR/ViT encoder-decoder)
    cfg_path = latex_dir / "model_config.json"
    cfg = {
        "model": repo,
        "input_width": 384,
        "input_height": 384,
        "grayscale": False,
        "trim_margins": True,
        "mean": [0.5, 0.5, 0.5],
        "std": [0.5, 0.5, 0.5],
        "bos_token_id": 1,
        "pad_token_id": 0,
        "eos_token_id": 2,
        "max_length": 512,
    }
    cfg_path.write_text(json.dumps(cfg, indent=2) + "\n", encoding="utf-8")
    print(f"[ok] Wrote {cfg_path}")


SLANET_DEFAULT_DICT = [
    "<thead>",
    "</thead>",
    "<tbody>",
    "</tbody>",
    "<tr>",
    "</tr>",
    "<td>",
    "<td",
    ">",
    "</td>",
    "<td></td>",
    ' colspan="2"',
    ' colspan="3"',
    ' colspan="4"',
    ' colspan="5"',
    ' colspan="6"',
    ' colspan="7"',
    ' colspan="8"',
    ' colspan="9"',
    ' colspan="10"',
    ' colspan="11"',
    ' colspan="12"',
    ' colspan="13"',
    ' colspan="14"',
    ' colspan="15"',
    ' colspan="16"',
    ' colspan="17"',
    ' colspan="18"',
    ' colspan="19"',
    ' rowspan="2"',
    ' rowspan="3"',
    ' rowspan="4"',
    ' rowspan="5"',
    ' rowspan="6"',
    ' rowspan="7"',
    ' rowspan="8"',
    ' rowspan="9"',
    ' rowspan="10"',
    ' rowspan="11"',
    ' rowspan="12"',
    ' rowspan="13"',
    ' rowspan="14"',
    ' rowspan="15"',
    ' rowspan="16"',
    ' rowspan="17"',
    ' rowspan="18"',
    ' rowspan="19"',
]


def extract_onnx_character_metadata(onnx_path: Path) -> list[str] | None:
    """Best-effort pure-stdlib extraction of Paddle/RapidTable embedded 'character' metadata."""
    data = onnx_path.read_bytes()
    marker = b"character"
    pos = data.rfind(marker)
    if pos < 0:
        return None
    # ONNX StringStringEntryProto stores key="character" followed by tag 0x12 + varint length + utf8 value.
    search_end = min(len(data), pos + 64)
    idx = pos + len(marker)
    while idx < search_end and data[idx] != 0x12:
        idx += 1
    if idx >= search_end:
        return None
    idx += 1
    length = 0
    shift = 0
    while idx < len(data):
        byte = data[idx]
        idx += 1
        length |= (byte & 0x7F) << shift
        if not (byte & 0x80):
            break
        shift += 7
    if length <= 0 or idx + length > len(data):
        return None
    text = data[idx : idx + length].decode("utf-8", errors="ignore")
    lines = [line for line in text.splitlines() if line]
    if any("<td>" in line or "<tr>" in line for line in lines):
        return lines
    return None


def install_table_model(target_root: Path, hf_endpoint: str) -> None:
    table_dir = target_root / "table"
    table_dir.mkdir(parents=True, exist_ok=True)
    dest_model = table_dir / "slanet_plus.onnx"
    if dest_model.exists():
        print(f"[skip] Already present: {dest_model}")
    else:
        urls = [
            "https://www.modelscope.cn/models/RapidAI/RapidTable/resolve/master/slanet-plus.onnx",
            f"{hf_endpoint.rstrip('/')}/opticsWolf/slanet-plus-onnx/resolve/main/slanet-plus.onnx",
        ]
        last_error: Exception | None = None
        for url in urls:
            try:
                download_file(url, dest_model)
                last_error = None
                break
            except Exception as exc:
                last_error = exc
                print(f"[warn] Failed {url}: {exc}")
        if last_error is not None:
            raise last_error

    dest_dict = table_dir / "table_structure_dict_ch.txt"
    if not dest_dict.exists():
        extracted = extract_onnx_character_metadata(dest_model)
        tokens = extracted if extracted else SLANET_DEFAULT_DICT
        dest_dict.write_text("\n".join(tokens) + "\n", encoding="utf-8", newline="\n")
        source_note = "embedded ONNX metadata" if extracted else "built-in SLANet_plus dictionary"
        print(f"[ok] Wrote {dest_dict} ({len(tokens)} tokens from {source_note})")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--target-dir",
        type=Path,
        default=default_target_dir(),
        help="Destination directory for offline_models (default: Snow Shot AppData/offline_models)",
    )
    parser.add_argument(
        "--mirror",
        choices=("huggingface", "hf-mirror"),
        default="hf-mirror",
        help="HuggingFace endpoint to use (default: hf-mirror for fast CN access)",
    )
    parser.add_argument("--skip-runtime", action="store_true", help="Skip ONNX Runtime download")
    parser.add_argument("--skip-latex", action="store_true", help="Skip Pix2Text-MFR LaTeX model")
    parser.add_argument("--skip-table", action="store_true", help="Skip SLANet_plus table model")
    args = parser.parse_args()

    hf_endpoint = (
        "https://hf-mirror.com" if args.mirror == "hf-mirror" else "https://huggingface.co"
    )
    args.target_dir.mkdir(parents=True, exist_ok=True)
    print(f"Target offline models directory: {args.target_dir}")

    if not args.skip_runtime:
        install_onnxruntime(args.target_dir)
    if not args.skip_latex:
        install_latex_model(args.target_dir, hf_endpoint)
    if not args.skip_table:
        install_table_model(args.target_dir, hf_endpoint)

    print("\nDone! Select 'Local offline (LaTeX)' or 'Local offline (Table)' in Snow Shot.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

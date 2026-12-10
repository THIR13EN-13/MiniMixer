from __future__ import annotations

import argparse
import concurrent.futures
import csv
import hashlib
import json
import math
import os
import random
import shutil
import sys
import tarfile
import time
import urllib.request
import zipfile
from pathlib import Path

import numpy as np

SAMPLE_RATE = 48_000
BAND_COUNT = 32
INPUT_SIZE = 96
HIDDEN_SIZE = 32
OUTPUT_SIZE = 33
CONTROL_INTERVAL = 64
BETA = 1.0 - math.exp(-1.0 / (SAMPLE_RATE * 0.010))
FREQUENCIES = 40.0 * (16000.0 / 40.0) ** (np.arange(31, dtype=np.float64) / 30.0)
ALPHAS = 1.0 - np.exp(-2.0 * np.pi * FREQUENCIES / SAMPLE_RATE)
CLEAN_URL = "https://www.openslr.org/resources/12/dev-clean.tar.gz"
NOISE_URL = "https://spib.linse.ufsc.br/data/noise/{}.mat"
NOISE_NAMES = ("babble", "factory1", "factory2", "destroyerengine", "f16", "pink", "white", "volvo")
TRAIN_NOISES = ("babble", "factory1", "destroyerengine", "f16", "pink", "white")
VAL_NOISES = ("factory2", "volvo")
ESC50_URL = "https://codeload.github.com/karolpiczak/ESC-50/zip/refs/heads/master"
HARD_NEGATIVE_CATEGORIES = (
    "keyboard_typing",
    "mouse_click",
    "door_wood_knock",
    "door_wood_creaks",
    "can_opening",
    "glass_breaking",
    "clock_tick",
    "footsteps",
)
DEFAULT_CACHE = Path.home() / ".cache" / "voice-denoise"
PROJECT_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_HEADER = PROJECT_ROOT / "Source" / "Plugin" / "VoiceDenoise" / "Native" / "VoiceDenoiseModelWeights.h"
BAND_CONFIG = {
    16: (4, 48, 64, 17),
    32: (5, 192, 96, 33),
    64: (6, 192, 96, 65),
}


def model_dimensions(band_count: int) -> tuple[int, int, int, int]:
    if band_count not in BAND_CONFIG:
        raise ValueError(f"Unsupported band count: {band_count}")
    return BAND_CONFIG[band_count]


def band_alphas(band_count: int) -> np.ndarray:
    model_dimensions(band_count)
    if band_count == BAND_COUNT:
        return ALPHAS
    frequencies = 40.0 * (16000.0 / 40.0) ** (np.arange(band_count - 1, dtype=np.float64) / (band_count - 2))
    return 1.0 - np.exp(-2.0 * np.pi * frequencies / SAMPLE_RATE)


def download_file(url: str, destination: Path) -> None:
    if destination.is_file() and destination.stat().st_size > 0:
        print(f"Using existing {destination}", flush=True)
        return
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_suffix(destination.suffix + ".part")
    request = urllib.request.Request(url, headers={"User-Agent": "MiniMixer-voice-denoise/1.0"})
    for attempt in range(3):
        try:
            with urllib.request.urlopen(request, timeout=120) as response, temporary.open("wb") as output:
                shutil.copyfileobj(response, output, length=1024 * 1024)
            os.replace(temporary, destination)
            print(f"Downloaded {url} -> {destination} ({destination.stat().st_size} bytes)", flush=True)
            return
        except Exception:
            if attempt == 2:
                raise
            time.sleep(2.0 * (attempt + 1))


def download_data(cache_dir: Path) -> None:
    raw = cache_dir / "raw"
    archive = cache_dir / "downloads" / "dev-clean.tar.gz"
    download_file(CLEAN_URL, archive)
    clean_root = raw / "LibriSpeech" / "LibriSpeech" / "dev-clean"
    if not clean_root.is_dir():
        destination = raw / "LibriSpeech"
        destination.mkdir(parents=True, exist_ok=True)
        with tarfile.open(archive, "r:gz") as bundle:
            root = destination.resolve()
            for member in bundle.getmembers():
                target = (destination / member.name).resolve()
                if root != target and root not in target.parents:
                    raise RuntimeError(f"Unsafe archive member: {member.name}")
            bundle.extractall(destination)
        print(f"Extracted {clean_root}", flush=True)
    for name in NOISE_NAMES:
        download_file(NOISE_URL.format(name), raw / "noisex92" / f"{name}.mat")


def download_hard_negative_data(cache_dir: Path) -> dict:
    manifest_path = cache_dir / "raw" / "ESC-50" / "hard_negative_manifest.json"
    if manifest_path.is_file():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        if all((manifest_path.parent / "audio" / clip["filename"]).is_file() for clip in manifest["clips"]):
            print(f"Using existing {manifest_path} ({len(manifest['clips'])} real clips)", flush=True)
            return manifest
    archive_path = cache_dir / "downloads" / "ESC-50-master.zip"
    download_file(ESC50_URL, archive_path)
    audio_dir = manifest_path.parent / "audio"
    metadata_dir = manifest_path.parent / "meta"
    audio_dir.mkdir(parents=True, exist_ok=True)
    metadata_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive_path) as archive:
        metadata_member = next(name for name in archive.namelist() if name.endswith("/meta/esc50.csv"))
        archive_root = metadata_member[: -len("/meta/esc50.csv")]
        rows = list(csv.DictReader(archive.read(metadata_member).decode("utf-8-sig").splitlines()))
        selected = [row for row in rows if row["category"] in HARD_NEGATIVE_CATEGORIES]
        expected = len(HARD_NEGATIVE_CATEGORIES) * 40
        if len(selected) != expected:
            raise RuntimeError(f"Expected {expected} selected ESC-50 clips, found {len(selected)}")
        metadata_path = metadata_dir / "esc50.csv"
        if not metadata_path.is_file():
            metadata_path.write_bytes(archive.read(metadata_member))
        clips = []
        for row in selected:
            filename = row["filename"]
            destination = audio_dir / filename
            if not destination.is_file() or destination.stat().st_size == 0:
                temporary = destination.with_suffix(".wav.part")
                with archive.open(f"{archive_root}/audio/{filename}") as source, temporary.open("wb") as output:
                    shutil.copyfileobj(source, output, length=1024 * 1024)
                os.replace(temporary, destination)
            fold = int(row["fold"])
            clips.append({
                "filename": filename,
                "category": row["category"],
                "fold": fold,
                "split": "validation" if fold == 5 else "train",
                "esc50_target": int(row["target"]),
                "esc50_esc10": row["esc10"] == "True",
            })
    manifest = {
        "dataset": "ESC-50",
        "source_url": ESC50_URL,
        "audio_source": "Real public Freesound recordings curated by ESC-50; no synthetic clicks",
        "categories": HARD_NEGATIVE_CATEGORIES,
        "split_rule": "Official folds 1-4 train, fold 5 validation; source files are disjoint",
        "clips": clips,
    }
    temporary = manifest_path.with_suffix(".tmp")
    temporary.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    os.replace(temporary, manifest_path)
    for split in ("train", "validation"):
        counts = {category: sum(clip["split"] == split and clip["category"] == category for clip in clips) for category in HARD_NEGATIVE_CATEGORIES}
        print(f"ESC-50 {split}: {counts}", flush=True)
    return manifest


def hard_negative_files(cache_dir: Path, split: str) -> list[Path]:
    manifest_path = cache_dir / "raw" / "ESC-50" / "hard_negative_manifest.json"
    manifest = download_hard_negative_data(cache_dir)
    files = [manifest_path.parent / "audio" / clip["filename"] for clip in manifest["clips"] if clip["split"] == split]
    if len(files) != len(HARD_NEGATIVE_CATEGORIES) * (8 if split == "validation" else 32):
        raise RuntimeError(f"Unexpected {split} hard-negative source count: {len(files)}")
    return files


def scipy_modules():
    from scipy import io, signal
    import soundfile as sf
    return io, signal, sf


def prepare_noise(cache_dir: Path, name: str) -> Path:
    io, signal, _ = scipy_modules()
    source = cache_dir / "raw" / "noisex92" / f"{name}.mat"
    destination = cache_dir / "prepared" / "noise" / f"{name}_48k.npy"
    if destination.is_file():
        return destination
    variables = io.loadmat(source)
    candidates = [value for key, value in variables.items() if not key.startswith("__") and isinstance(value, np.ndarray)]
    if len(candidates) != 1:
        raise RuntimeError(f"Cannot identify noise samples in {source}: {list(variables)}")
    audio = np.squeeze(candidates[0])
    if audio.ndim != 1:
        raise RuntimeError(f"Noise is not mono: {source}, shape={audio.shape}")
    if np.issubdtype(audio.dtype, np.integer):
        scale = float(max(abs(np.iinfo(audio.dtype).min), np.iinfo(audio.dtype).max))
        audio = audio.astype(np.float32) / scale
    else:
        audio = audio.astype(np.float32)
    divisor = math.gcd(SAMPLE_RATE, 19_980)
    audio = signal.resample_poly(audio, SAMPLE_RATE // divisor, 19_980 // divisor).astype(np.float32)
    destination.parent.mkdir(parents=True, exist_ok=True)
    temporary = destination.with_suffix(".tmp.npy")
    np.save(temporary, audio)
    os.replace(temporary, destination)
    return destination


def load_clean(path: Path) -> np.ndarray:
    _, signal, sf = scipy_modules()
    audio, rate = sf.read(path, dtype="float32", always_2d=False)
    if audio.ndim != 1:
        audio = np.mean(audio, axis=1, dtype=np.float32)
    if rate != SAMPLE_RATE:
        divisor = math.gcd(SAMPLE_RATE, rate)
        audio = signal.resample_poly(audio, SAMPLE_RATE // divisor, rate // divisor).astype(np.float32)
    return np.ascontiguousarray(audio)


def synthetic_noise(rng: np.random.Generator, samples: int) -> np.ndarray:
    _, signal, _ = scipy_modules()
    time_axis = np.arange(samples, dtype=np.float32) / SAMPLE_RATE
    cutoff = float(rng.uniform(500.0, 5000.0))
    sos = signal.butter(2, cutoff, btype="lowpass", fs=SAMPLE_RATE, output="sos")
    fan = signal.sosfilt(sos, rng.standard_normal(samples)).astype(np.float32)
    fan *= 0.7 + 0.3 * np.sin(2.0 * np.pi * float(rng.uniform(0.1, 1.5)) * time_axis + float(rng.uniform(0, 2 * np.pi)))
    fundamental = float(rng.choice((50.0, 60.0, 100.0, 120.0)))
    hum = np.zeros(samples, dtype=np.float32)
    for harmonic in range(1, 7):
        phase = float(rng.uniform(0.0, 2.0 * np.pi))
        hum += (float(rng.uniform(0.05, 0.35)) / harmonic) * np.sin(
            2.0 * np.pi * fundamental * harmonic * time_axis + phase
        ).astype(np.float32)
    if rng.random() < 0.5:
        return fan + hum
    return fan if rng.random() < 0.5 else hum


def causal_control_powers(signals: np.ndarray, band_count: int = BAND_COUNT) -> tuple[np.ndarray, np.ndarray]:
    """signals: [mixture, clean, scaled noise] in sample order."""
    _, signal, _ = scipy_modules()
    if signals.ndim != 2 or signals.shape[0] != 3 or signals.shape[1] % CONTROL_INTERVAL != 0:
        raise ValueError(f"Unexpected analysis shape: {signals.shape}")
    alphas = band_alphas(band_count)
    frames = signals.shape[1] // CONTROL_INTERVAL
    powers = np.empty((3, band_count, frames), dtype=np.float32)
    noise_band_power = np.empty(band_count, dtype=np.float32)
    rest = np.ascontiguousarray(signals, dtype=np.float32).copy()
    beta = np.float32(BETA)
    power_b = np.array([beta], dtype=np.float32)
    power_a = np.array([1.0, -(1.0 - beta)], dtype=np.float32)
    for band in range(band_count):
        if band < band_count - 1:
            alpha = np.float32(alphas[band])
            low = signal.lfilter(
                np.array([alpha], dtype=np.float32),
                np.array([1.0, -(1.0 - alpha)], dtype=np.float32),
                rest,
                axis=-1,
            ).astype(np.float32, copy=False)
            rest -= low
        else:
            low = rest
        squared = low * low
        noise_band_power[band] = np.mean(squared[2], dtype=np.float64)
        envelope = signal.lfilter(power_b, power_a, squared, axis=-1)
        powers[:, band, :] = envelope[:, CONTROL_INTERVAL - 1 :: CONTROL_INTERVAL]
    return powers, noise_band_power


def make_example(
    index: int,
    seed: int,
    split_seed: int,
    clean_files: list[Path],
    noise_files: dict[str, Path],
    noise_names: tuple[str, ...],
    samples: int,
    synthetic_probability: float,
    band_count: int = BAND_COUNT,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, float]:
    rng = np.random.default_rng(seed + split_seed + index * 1_000_003)
    clean_path = clean_files[int(rng.integers(len(clean_files)))]
    source = load_clean(clean_path)
    if source.size >= samples:
        start = int(rng.integers(source.size - samples + 1))
        clean = source[start : start + samples].copy()
    else:
        clean = np.zeros(samples, dtype=np.float32)
        start = int(rng.integers(samples - source.size + 1))
        clean[start : start + source.size] = source
    if rng.random() < 0.70:
        for _ in range(int(rng.integers(1, 4))):
            pause = min(samples, int(rng.uniform(0.08, 0.45) * SAMPLE_RATE))
            start = int(rng.integers(samples - pause + 1))
            clean[start : start + pause] = 0.0
    if float(np.mean(clean * clean)) < 1e-10:
        clean = np.zeros(samples, dtype=np.float32)
        count = min(source.size, samples)
        clean[:count] = source[:count]

    if rng.random() < synthetic_probability:
        noise = synthetic_noise(rng, samples)
        noise_name = "synthetic-fan-hum"
    else:
        noise_name = noise_names[int(rng.integers(len(noise_names)))]
        noise_source = np.load(noise_files[noise_name], mmap_mode="r")
        start = int(rng.integers(noise_source.size - samples + 1))
        noise = np.array(noise_source[start : start + samples], dtype=np.float32, copy=True)
    clean_energy = max(float(np.mean(clean * clean)), 1e-12)
    noise_energy = max(float(np.mean(noise * noise)), 1e-12)
    snr_db = float(rng.uniform(-5.0, 20.0))
    noise *= math.sqrt(clean_energy / noise_energy) * (10.0 ** (-snr_db / 20.0))
    gain = 10.0 ** (float(rng.uniform(-6.0, 3.0)) / 20.0)
    clean *= gain
    noise *= gain
    mixture = clean + noise
    powers, noise_power = causal_control_powers(np.stack((mixture, clean, noise)), band_count)
    mix_power = powers[0]
    clean_power = powers[1]
    noise_frame_power = powers[2]
    fast_db = 10.0 * np.log10(mix_power + 1e-12)
    noise_db = 10.0 * np.log10(noise_power + 1e-12)
    fast_feature = np.clip((fast_db + 60.0) / 60.0, -1.0, 1.0)
    noise_feature = np.clip((noise_db + 60.0) / 60.0, -1.0, 1.0)
    difference_feature = np.clip((fast_db - noise_db[:, None]) / 30.0, -1.0, 1.0)
    features = np.concatenate((fast_feature.T, np.broadcast_to(noise_feature, (mix_power.shape[1], band_count)), difference_feature.T), axis=1)
    masks = (clean_power / (clean_power + noise_frame_power + 1e-12)).T
    voice = (np.sum(clean_power, axis=0) > 0.25 * np.sum(noise_frame_power, axis=0)).astype(np.float32)[:, None]
    return (
        np.ascontiguousarray(features, dtype=np.float32),
        np.ascontiguousarray(masks, dtype=np.float32),
        voice,
        snr_db,
    )


def make_hard_negative_example(
    index: int,
    seed: int,
    split_seed: int,
    source_files: list[Path],
    samples: int,
    band_count: int = BAND_COUNT,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    rng = np.random.default_rng(seed + split_seed + index * 1_000_033)
    noise = None
    for _ in range(8):
        source_path = source_files[int(rng.integers(len(source_files)))]
        source = load_clean(source_path)
        if source.size >= samples:
            start = int(rng.integers(source.size - samples + 1))
            candidate = source[start : start + samples].copy()
        else:
            candidate = np.zeros(samples, dtype=np.float32)
            start = int(rng.integers(samples - source.size + 1))
            candidate[start : start + source.size] = source
        if float(np.mean(candidate * candidate)) > 1e-9:
            noise = candidate
            break
    if noise is None:
        raise RuntimeError(f"Could not find an active hard-negative crop for example {index}")
    noise *= 10.0 ** (float(rng.uniform(-12.0, 3.0)) / 20.0)
    clean = np.zeros(samples, dtype=np.float32)
    powers, noise_power = causal_control_powers(np.stack((noise, clean, noise)), band_count)
    fast_db = 10.0 * np.log10(powers[0] + 1e-12)
    noise_db = 10.0 * np.log10(noise_power + 1e-12)
    fast_feature = np.clip((fast_db + 60.0) / 60.0, -1.0, 1.0)
    noise_feature = np.clip((noise_db + 60.0) / 60.0, -1.0, 1.0)
    difference_feature = np.clip((fast_db - noise_db[:, None]) / 30.0, -1.0, 1.0)
    features = np.concatenate((fast_feature.T, np.broadcast_to(noise_feature, (fast_db.shape[1], band_count)), difference_feature.T), axis=1)
    masks = np.zeros((fast_db.shape[1], band_count), dtype=np.float32)
    voice = np.zeros((fast_db.shape[1], 1), dtype=np.float32)
    return np.ascontiguousarray(features, dtype=np.float32), masks, voice


def dataset_signature(config: dict) -> str:
    return hashlib.sha256(json.dumps(config, sort_keys=True).encode("utf-8")).hexdigest()


def build_split(
    run_dir: Path,
    split: str,
    seed: int,
    split_seed: int,
    clean_files: list[Path],
    noise_files: dict[str, Path],
    noise_names: tuple[str, ...],
    examples: int,
    samples: int,
    synthetic_probability: float,
    workers: int,
    band_count: int = BAND_COUNT,
) -> dict:
    directory = run_dir / "features"
    directory.mkdir(parents=True, exist_ok=True)
    frames = samples // CONTROL_INTERVAL
    config = {
        "version": 1,
        "split": split,
        "seed": seed,
        "split_seed": split_seed,
        "examples": examples,
        "samples": samples,
        "synthetic_probability": synthetic_probability,
        "clean_files": [str(path) for path in clean_files],
        "noise_names": noise_names,
    }
    if band_count != BAND_COUNT:
        config["band_count"] = band_count
    metadata_path = directory / f"{split}.json"
    paths = {name: directory / f"{split}_{name}.npy" for name in ("features", "masks", "voice")}
    if metadata_path.is_file() and all(path.is_file() for path in paths.values()):
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
        if metadata.get("signature") == dataset_signature(config):
            print(f"Using cached {split} features", flush=True)
            return metadata
    arrays = {
        "features": np.lib.format.open_memmap(paths["features"], mode="w+", dtype=np.float32, shape=(examples, frames, 3 * band_count)),
        "masks": np.lib.format.open_memmap(paths["masks"], mode="w+", dtype=np.float32, shape=(examples, frames, band_count)),
        "voice": np.lib.format.open_memmap(paths["voice"], mode="w+", dtype=np.float32, shape=(examples, frames, 1)),
    }
    started = time.time()
    completed = 0
    snr_values = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as executor:
        futures = {
            executor.submit(
                make_example,
                index,
                seed,
                split_seed,
                clean_files,
                noise_files,
                noise_names,
                samples,
                synthetic_probability,
                band_count,
            ): index
            for index in range(examples)
        }
        for future in concurrent.futures.as_completed(futures):
            index = futures[future]
            features, masks, voice, snr_db = future.result()
            arrays["features"][index] = features
            arrays["masks"][index] = masks
            arrays["voice"][index] = voice
            snr_values.append(snr_db)
            completed += 1
            if completed == examples or completed % max(1, examples // 10) == 0:
                print(f"{split}: {completed}/{examples} examples, {time.time() - started:.1f}s", flush=True)
    for array in arrays.values():
        array.flush()
    del arrays
    metadata = {
        **config,
        "signature": dataset_signature(config),
        "frames_per_example": frames,
        "audio_seconds": examples * samples / SAMPLE_RATE,
        "snr_min": min(snr_values),
        "snr_max": max(snr_values),
        "voice_frame_fraction": float(np.mean(np.load(paths["voice"], mmap_mode="r"))),
        "generation_seconds": time.time() - started,
    }
    metadata_path.write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    return metadata


def build_hard_negative_split(
    run_dir: Path,
    split: str,
    seed: int,
    split_seed: int,
    source_files: list[Path],
    examples: int,
    samples: int,
    workers: int,
    band_count: int = BAND_COUNT,
) -> dict:
    directory = run_dir / "features"
    directory.mkdir(parents=True, exist_ok=True)
    frames = samples // CONTROL_INTERVAL
    prefix = f"hard_{split}"
    config = {
        "version": 1,
        "type": "pure-real-hard-negative",
        "split": split,
        "seed": seed,
        "split_seed": split_seed,
        "examples": examples,
        "samples": samples,
        "source_files": [str(path) for path in source_files],
    }
    if band_count != BAND_COUNT:
        config["band_count"] = band_count
    metadata_path = directory / f"{prefix}.json"
    paths = {name: directory / f"{prefix}_{name}.npy" for name in ("features", "masks", "voice")}
    signature = dataset_signature(config)
    if metadata_path.is_file() and all(path.is_file() for path in paths.values()):
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
        if metadata.get("signature") == signature:
            print(f"Using cached {prefix} features", flush=True)
            return metadata
    arrays = {
        "features": np.lib.format.open_memmap(paths["features"], mode="w+", dtype=np.float32, shape=(examples, frames, 3 * band_count)),
        "masks": np.lib.format.open_memmap(paths["masks"], mode="w+", dtype=np.float32, shape=(examples, frames, band_count)),
        "voice": np.lib.format.open_memmap(paths["voice"], mode="w+", dtype=np.float32, shape=(examples, frames, 1)),
    }
    started = time.time()
    completed = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as executor:
        futures = {
            executor.submit(make_hard_negative_example, index, seed, split_seed, source_files, samples, band_count): index
            for index in range(examples)
        }
        for future in concurrent.futures.as_completed(futures):
            index = futures[future]
            features, masks, voice = future.result()
            arrays["features"][index] = features
            arrays["masks"][index] = masks
            arrays["voice"][index] = voice
            completed += 1
            if completed == examples or completed % max(1, examples // 10) == 0:
                print(f"{prefix}: {completed}/{examples} examples, {time.time() - started:.1f}s", flush=True)
    for array in arrays.values():
        array.flush()
    del arrays
    metadata = {
        **config,
        "signature": signature,
        "frames_per_example": frames,
        "audio_seconds": examples * samples / SAMPLE_RATE,
        "unique_source_files": len(source_files),
        "voice_frame_fraction": float(np.mean(np.load(paths["voice"], mmap_mode="r"))),
        "mask_max": float(np.max(np.load(paths["masks"], mmap_mode="r"))),
        "generation_seconds": time.time() - started,
    }
    if metadata["voice_frame_fraction"] != 0.0 or metadata["mask_max"] != 0.0:
        raise RuntimeError("Pure hard-negative targets must be exactly zero")
    metadata_path.write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    return metadata


class VoiceDenoiseModel:
    def __new__(cls, band_count: int = BAND_COUNT):
        import torch

        _, feature_dim, hidden_size, output_size = model_dimensions(band_count)

        class Model(torch.nn.Module):
            def __init__(self):
                super().__init__()
                self.gru = torch.nn.GRU(input_size=feature_dim, hidden_size=hidden_size, num_layers=2, batch_first=True)
                self.output = torch.nn.Linear(hidden_size, output_size)

            def forward(self, features):
                sequence, _ = self.gru(features)
                return self.output(sequence)

        return Model()


def move_batch(batch, device):
    features, masks, voice = batch
    return features.to(device, non_blocking=True), masks.to(device, non_blocking=True), voice.to(device, non_blocking=True)


def evaluate_or_train(model, loader, device, optimizer, voice_weight: float):
    import torch
    import torch.nn.functional as functional

    training = optimizer is not None
    band_count = model.gru.input_size // 3
    model.train(training)
    totals = np.zeros(3, dtype=np.float64)
    count = 0
    context = torch.enable_grad() if training else torch.no_grad()
    with context:
        for batch in loader:
            features, masks, voice = move_batch(batch, device)
            if training:
                optimizer.zero_grad(set_to_none=True)
            outputs = model(features)
            mask_loss = functional.mse_loss(torch.sigmoid(outputs[..., :band_count]), masks)
            voice_loss = functional.binary_cross_entropy_with_logits(outputs[..., band_count], voice[..., 0])
            loss = mask_loss + voice_weight * voice_loss
            if training:
                loss.backward()
                torch.nn.utils.clip_grad_norm_(model.parameters(), max_norm=1.0)
                optimizer.step()
            batch_size = features.shape[0]
            totals += np.array([loss.item(), mask_loss.item(), voice_loss.item()]) * batch_size
            count += batch_size
    return totals / count


def loss_metrics(values: np.ndarray) -> dict:
    return {"loss": float(values[0]), "mask_mse": float(values[1]), "voice_bce": float(values[2])}


def load_feature_dataset(run_dir: Path, prefix: str):
    import torch
    from torch.utils.data import TensorDataset

    directory = run_dir / "features"
    features = torch.from_numpy(np.load(directory / f"{prefix}_features.npy"))
    masks = torch.from_numpy(np.load(directory / f"{prefix}_masks.npy"))
    voice = torch.from_numpy(np.load(directory / f"{prefix}_voice.npy"))
    return TensorDataset(features, masks, voice)


def train_weighted_epoch(model, loader, device, optimizer, voice_weight: float):
    import torch
    import torch.nn.functional as functional

    band_count = model.gru.input_size // 3
    model.train()
    totals = np.zeros(3, dtype=np.float64)
    count = 0
    for features, masks, voice, weights in loader:
        features = features.to(device, non_blocking=True)
        masks = masks.to(device, non_blocking=True)
        voice = voice.to(device, non_blocking=True)
        weights = weights.to(device, non_blocking=True)
        optimizer.zero_grad(set_to_none=True)
        outputs = model(features)
        mask_per_example = functional.mse_loss(torch.sigmoid(outputs[..., :band_count]), masks, reduction="none").mean(dim=(1, 2))
        voice_per_example = functional.binary_cross_entropy_with_logits(outputs[..., band_count], voice[..., 0], reduction="none").mean(dim=1)
        loss_per_example = mask_per_example + voice_weight * voice_per_example
        loss = torch.sum(loss_per_example * weights) / torch.sum(weights)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), max_norm=1.0)
        optimizer.step()
        batch_size = features.shape[0]
        totals += np.array([
            loss.item(),
            float(torch.mean(mask_per_example).item()),
            float(torch.mean(voice_per_example).item()),
        ]) * batch_size
        count += batch_size
    return totals / count


def hard_negative_metrics(model, loader, device, voice_weight: float) -> dict:
    import torch
    import torch.nn.functional as functional

    band_count = model.gru.input_size // 3
    model.eval()
    loss_totals = np.zeros(3, dtype=np.float64)
    batch_count = 0
    frame_count = 0
    voice_above = 0
    voice_probability_sum = 0.0
    mask_sum = 0.0
    mask_count = 0
    with torch.no_grad():
        for batch in loader:
            features, masks, voice = move_batch(batch, device)
            outputs = model(features)
            predicted_masks = torch.sigmoid(outputs[..., :band_count])
            voice_probabilities = torch.sigmoid(outputs[..., band_count])
            mask_loss = functional.mse_loss(predicted_masks, masks)
            voice_loss = functional.binary_cross_entropy_with_logits(outputs[..., band_count], voice[..., 0])
            loss = mask_loss + voice_weight * voice_loss
            batch_size = features.shape[0]
            loss_totals += np.array([loss.item(), mask_loss.item(), voice_loss.item()]) * batch_size
            batch_count += batch_size
            frames = voice_probabilities.numel()
            frame_count += frames
            voice_above += int(torch.count_nonzero(voice_probabilities > 0.5).item())
            voice_probability_sum += float(torch.sum(voice_probabilities).item())
            mask_sum += float(torch.sum(predicted_masks).item())
            mask_count += predicted_masks.numel()
    values = loss_totals / batch_count
    return {
        **loss_metrics(values),
        "voice_prob_above_0_5": voice_above / frame_count,
        "mean_voice_prob": voice_probability_sum / frame_count,
        "mean_band_mask": mask_sum / mask_count,
        "control_frames": frame_count,
    }


def save_checkpoint(path: Path, payload: dict) -> None:
    import torch

    temporary = path.with_suffix(".tmp")
    torch.save(payload, temporary)
    os.replace(temporary, path)


def verify_gru_formula(model) -> float:
    import torch

    model.eval()
    device = next(model.parameters()).device
    generator = torch.Generator(device=device).manual_seed(9182)
    features = torch.randn((2, 1, model.gru.input_size), generator=generator, device=device)
    hidden = torch.randn((model.gru.num_layers, 2, model.gru.hidden_size), generator=generator, device=device)
    with torch.no_grad():
        recurrent, expected_hidden = model.gru(features, hidden)
        expected = model.output(recurrent)
        actual_hidden = hidden.clone()
        sequence = features
        for layer in range(model.gru.num_layers):
            weight_ih = getattr(model.gru, f"weight_ih_l{layer}")
            weight_hh = getattr(model.gru, f"weight_hh_l{layer}")
            bias_ih = getattr(model.gru, f"bias_ih_l{layer}")
            bias_hh = getattr(model.gru, f"bias_hh_l{layer}")
            wir, wiz, win = weight_ih.chunk(3, dim=0)
            whr, whz, whn = weight_hh.chunk(3, dim=0)
            bir, biz, bin_ = bias_ih.chunk(3, dim=0)
            bhr, bhz, bhn = bias_hh.chunk(3, dim=0)
            x = sequence[:, 0, :]
            h = hidden[layer]
            r = torch.sigmoid(x @ wir.T + bir + h @ whr.T + bhr)
            z = torch.sigmoid(x @ wiz.T + biz + h @ whz.T + bhz)
            n = torch.tanh(x @ win.T + bin_ + r * (h @ whn.T + bhn))
            actual_hidden[layer] = (1.0 - z) * n + z * h
            sequence = actual_hidden[layer].unsqueeze(1)
        actual = sequence[:, 0, :] @ model.output.weight.T + model.output.bias
        hidden_error = float(torch.max(torch.abs(actual_hidden - expected_hidden)).cpu())
        output_error = float(torch.max(torch.abs(actual - expected[:, 0, :])).cpu())
    error = max(hidden_error, output_error)
    if error > 2e-5:
        raise RuntimeError(f"GRU formula verification failed: {error}")
    return error


def format_array(name: str, values: np.ndarray) -> str:
    def literal(value: float) -> str:
        text = f"{value:.9g}"
        if "." not in text and "e" not in text:
            text += ".0"
        return text + "f"

    flat = np.ascontiguousarray(values).reshape(-1)
    lines = [f"inline constexpr float {name}[] = {{"]
    for start in range(0, flat.size, 6):
        lines.append("    " + ", ".join(literal(float(value)) for value in flat[start : start + 6]) + ",")
    lines.append("};")
    return "\n".join(lines)


def export_header(checkpoint_path: Path, output_path: Path) -> float:
    import re
    import torch

    checkpoint = torch.load(checkpoint_path, map_location="cpu", weights_only=False)
    model = VoiceDenoiseModel()
    model.load_state_dict(checkpoint["model_state"])
    gru_error = verify_gru_formula(model)
    hidden_size = model.gru.hidden_size
    output_size = model.output.out_features
    feature_size = model.gru.input_size
    arrays = (
        ("modelWeightIh", model.gru.weight_ih_l0, (3 * hidden_size, feature_size)),
        ("modelWeightHh", model.gru.weight_hh_l0, (3 * hidden_size, hidden_size)),
        ("modelBiasIh", model.gru.bias_ih_l0, (3 * hidden_size,)),
        ("modelBiasHh", model.gru.bias_hh_l0, (3 * hidden_size,)),
        ("modelWeightIhL1", model.gru.weight_ih_l1, (3 * hidden_size, hidden_size)),
        ("modelWeightHhL1", model.gru.weight_hh_l1, (3 * hidden_size, hidden_size)),
        ("modelBiasIhL1", model.gru.bias_ih_l1, (3 * hidden_size,)),
        ("modelBiasHhL1", model.gru.bias_hh_l1, (3 * hidden_size,)),
        ("modelWeightOut", model.output.weight, (output_size, hidden_size)),
        ("modelBiasOut", model.output.bias, (output_size,)),
    )
    sections = [
        "#pragma once",
        "",
        "namespace minimixer::vd",
        "{",
        "inline constexpr bool hasEmbeddedModel = true;",
        f"inline constexpr int modelInputSize = {feature_size};",
        f"inline constexpr int modelHiddenSize = {hidden_size};",
        "inline constexpr int modelBandCount = 32;",
        f"inline constexpr int modelOutputSize = {output_size};",
        f"// Trained checkpoint: epoch {checkpoint['epoch']}, validation loss {checkpoint['val_loss']:.9f}.",
        "",
    ]
    for name, tensor, shape in arrays:
        value = tensor.detach().cpu().numpy()
        if value.shape != shape:
            raise RuntimeError(f"Invalid {name} shape: {value.shape}, expected {shape}")
        if not np.all(np.isfinite(value)):
            raise RuntimeError(f"Non-finite values in {name}")
        sections.extend((format_array(name, value), ""))
    sections.extend(("} // namespace minimixer::vd", ""))
    output_path.parent.mkdir(parents=True, exist_ok=True)
    exported_text = "\n".join(sections)
    output_path.write_text(exported_text, encoding="utf-8", newline="\n")
    for name, tensor, shape in arrays:
        match = re.search(rf"inline constexpr float {name}\[\] = \{{(.*?)\}};", exported_text, re.DOTALL)
        if match is None:
            raise RuntimeError(f"Missing exported array {name}")
        tokens = re.findall(r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[-+]?\d+)?f", match.group(1))
        exported_values = np.array([float(token[:-1]) for token in tokens], dtype=np.float32)
        expected_values = tensor.detach().cpu().numpy().reshape(-1)
        if exported_values.size != expected_values.size or not np.array_equal(exported_values, expected_values):
            raise RuntimeError(f"Header readback mismatch for {name}: {exported_values.size} values")
    print(f"Exported {output_path} (GRU formula max error {gru_error:.3g}; header readback exact)", flush=True)
    return gru_error


def export_band_header(checkpoint_path: Path, output_path: Path, band_count: int) -> dict:
    import re
    import torch

    levels, feature_dim, hidden_size, output_size = model_dimensions(band_count)
    if band_count == BAND_COUNT:
        raise ValueError("Use export_header for the protected 32-band baseline")
    checkpoint = torch.load(checkpoint_path, map_location="cpu", weights_only=False)
    model = VoiceDenoiseModel(band_count)
    model.load_state_dict(checkpoint["model_state"])
    gru_error = verify_gru_formula(model)
    checkpoint_hash = hashlib.sha256(checkpoint_path.read_bytes()).hexdigest()
    original = checkpoint["original_validation"]
    hard = checkpoint.get("hard_negative_validation")

    def scalar(value: float) -> str:
        text = f"{float(value):.9g}"
        if "." not in text and "e" not in text:
            text += ".0"
        return text + "f"

    arrays = (
        ("modelWeightIh", "gru.weight_ih_l0", model.gru.weight_ih_l0, (3 * hidden_size, feature_dim)),
        ("modelWeightHh", "gru.weight_hh_l0", model.gru.weight_hh_l0, (3 * hidden_size, hidden_size)),
        ("modelBiasIh", "gru.bias_ih_l0", model.gru.bias_ih_l0, (3 * hidden_size,)),
        ("modelBiasHh", "gru.bias_hh_l0", model.gru.bias_hh_l0, (3 * hidden_size,)),
        ("modelWeightIhL1", "gru.weight_ih_l1", model.gru.weight_ih_l1, (3 * hidden_size, hidden_size)),
        ("modelWeightHhL1", "gru.weight_hh_l1", model.gru.weight_hh_l1, (3 * hidden_size, hidden_size)),
        ("modelBiasIhL1", "gru.bias_ih_l1", model.gru.bias_ih_l1, (3 * hidden_size,)),
        ("modelBiasHhL1", "gru.bias_hh_l1", model.gru.bias_hh_l1, (3 * hidden_size,)),
        ("modelWeightOut", "output.weight", model.output.weight, (output_size, hidden_size)),
        ("modelBiasOut", "output.bias", model.output.bias, (output_size,)),
    )
    namespace = f"VoiceDenoiseModel{band_count}"
    source_path = checkpoint_path.resolve().as_posix().replace('"', '\\"')
    sections = [
        "#pragma once",
        "",
        f"namespace {namespace}",
        "{",
        "inline constexpr bool hasEmbeddedModel = true;",
        f"inline constexpr int treeLevels = {levels};",
        f"inline constexpr int bandCount = {band_count};",
        f"inline constexpr int featureDim = {feature_dim};",
        f"inline constexpr int hiddenSize = {hidden_size};",
        f"inline constexpr int outputSize = {output_size};",
        f"inline constexpr int sourceEpoch = {checkpoint['epoch']};",
        f"inline constexpr const char* sourceCheckpoint = \"{source_path}\";",
        f"inline constexpr const char* sourceCheckpointSha256 = \"{checkpoint_hash}\";",
        f"inline constexpr float originalValidationLoss = {scalar(original['loss'])};",
        f"inline constexpr float originalValidationMaskMse = {scalar(original['mask_mse'])};",
        f"inline constexpr float originalValidationVoiceBce = {scalar(original['voice_bce'])};",
    ]
    if hard is not None:
        sections.extend((
            f"inline constexpr float hardNegativeLoss = {scalar(hard['loss'])};",
            f"inline constexpr float hardNegativeMaskMse = {scalar(hard['mask_mse'])};",
            f"inline constexpr float hardNegativeVoiceBce = {scalar(hard['voice_bce'])};",
            f"inline constexpr float hardNegativeVoiceProbAbove05 = {scalar(hard['voice_prob_above_0_5'])};",
            f"inline constexpr float hardNegativeMeanVoiceProb = {scalar(hard['mean_voice_prob'])};",
            f"inline constexpr float hardNegativeMeanBandMask = {scalar(hard['mean_band_mask'])};",
        ))
    sections.append("")
    readback_state = {}
    for name, state_key, tensor, shape in arrays:
        value = tensor.detach().cpu().numpy()
        if value.shape != shape:
            raise RuntimeError(f"Invalid {name} shape: {value.shape}, expected {shape}")
        if not np.all(np.isfinite(value)):
            raise RuntimeError(f"Non-finite values in {name}")
        sections.extend((format_array(name, value), ""))
        readback_state[state_key] = (value.reshape(-1), shape)
    sections.extend((f"}} // namespace {namespace}", ""))
    output_path.parent.mkdir(parents=True, exist_ok=True)
    exported_text = "\n".join(sections)
    output_path.write_text(exported_text, encoding="utf-8", newline="\n")
    restored_state = {}
    for name, state_key, tensor, shape in arrays:
        match = re.search(rf"inline constexpr float {name}\[\] = \{{(.*?)\}};", exported_text, re.DOTALL)
        if match is None:
            raise RuntimeError(f"Missing exported array {name}")
        tokens = re.findall(r"[-+]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[-+]?\d+)?f", match.group(1))
        exported_values = np.array([float(token[:-1]) for token in tokens], dtype=np.float32)
        expected_values = tensor.detach().cpu().numpy().reshape(-1)
        if exported_values.size != expected_values.size or not np.array_equal(exported_values, expected_values):
            raise RuntimeError(f"Header readback mismatch for {name}: {exported_values.size} values")
        restored_state[state_key] = torch.from_numpy(exported_values.reshape(shape).copy())
    restored_model = VoiceDenoiseModel(band_count)
    restored_model.load_state_dict(restored_state)
    generator = torch.Generator().manual_seed(71_216 + band_count)
    features = torch.randn((2, 7, feature_dim), generator=generator)
    with torch.no_grad():
        expected_output = model(features)
        restored_output = restored_model(features)
    checkpoint_output_error = float(torch.max(torch.abs(expected_output - restored_output)))
    if checkpoint_output_error != 0.0:
        raise RuntimeError(f"Checkpoint/header inference mismatch: {checkpoint_output_error}")
    result = {
        "namespace": namespace,
        "gru_formula_max_error": gru_error,
        "header_readback_exact": True,
        "checkpoint_output_max_error": checkpoint_output_error,
        "source_checkpoint_sha256": checkpoint_hash,
    }
    print(f"Exported {output_path} ({json.dumps(result)})", flush=True)
    return result


def reference_analysis(signal_values: np.ndarray, band_count: int = BAND_COUNT) -> tuple[np.ndarray, np.ndarray]:
    alphas = band_alphas(band_count)
    count = signal_values.size
    frames = count // CONTROL_INTERVAL
    powers = np.zeros((band_count, frames), dtype=np.float32)
    noise_mean = np.zeros(band_count, dtype=np.float32)
    states = np.zeros(band_count - 1, dtype=np.float32)
    envelopes = np.zeros(band_count, dtype=np.float32)
    square_sum = np.zeros(band_count, dtype=np.float64)
    for index, value in enumerate(signal_values):
        rest = np.float32(value)
        for band in range(band_count - 1):
            alpha = np.float32(alphas[band])
            low = np.float32(states[band] + alpha * np.float32(rest - states[band]))
            states[band] = low
            rest = np.float32(rest - low)
            squared = np.float32(low * low)
            square_sum[band] += float(squared)
            envelopes[band] = np.float32(envelopes[band] + np.float32(BETA) * np.float32(squared - envelopes[band]))
            if index % CONTROL_INTERVAL == CONTROL_INTERVAL - 1:
                powers[band, index // CONTROL_INTERVAL] = envelopes[band]
        squared = np.float32(rest * rest)
        square_sum[band_count - 1] += float(squared)
        envelopes[band_count - 1] = np.float32(envelopes[band_count - 1] + np.float32(BETA) * np.float32(squared - envelopes[band_count - 1]))
        if index % CONTROL_INTERVAL == CONTROL_INTERVAL - 1:
            powers[band_count - 1, index // CONTROL_INTERVAL] = envelopes[band_count - 1]
    return powers, (square_sum / count).astype(np.float32)


def self_test() -> dict:
    rng = np.random.default_rng(1234)
    values = rng.standard_normal(CONTROL_INTERVAL * 5).astype(np.float32) * 0.1
    signals = np.stack((values, values * 0.5, values * 0.25))
    results = {}
    for band_count in (16, 32, 64):
        levels, feature_dim, hidden_size, output_size = model_dimensions(band_count)
        if 1 << levels != band_count:
            raise RuntimeError(f"Invalid complementary-tree level count for {band_count} bands")
        alphas = band_alphas(band_count)
        vector_powers, vector_mean = causal_control_powers(signals, band_count)
        reference_powers, reference_mean = reference_analysis(values, band_count)
        power_error = float(np.max(np.abs(vector_powers[0] - reference_powers)))
        mean_error = float(np.max(np.abs(vector_mean - reference_mean * (0.25 ** 2))))
        if power_error > 2e-6 or mean_error > 2e-6:
            raise RuntimeError(f"Filterbank mismatch ({band_count} bands): power={power_error}, mean={mean_error}")
        reconstruction = np.zeros_like(values)
        states = np.zeros(band_count - 1, dtype=np.float32)
        for index, value in enumerate(values):
            rest_sample = np.float32(value)
            reconstructed = np.float32(0.0)
            for band in range(band_count - 1):
                alpha = np.float32(alphas[band])
                low = np.float32(states[band] + alpha * np.float32(rest_sample - states[band]))
                states[band] = low
                rest_sample = np.float32(rest_sample - low)
                reconstructed = np.float32(reconstructed + low)
            reconstruction[index] = np.float32(reconstructed + rest_sample)
        reconstruction_error = float(np.max(np.abs(reconstruction - values)))
        if reconstruction_error > 2e-6:
            raise RuntimeError(f"Filterbank unit-gain reconstruction mismatch ({band_count} bands): {reconstruction_error}")
        model = VoiceDenoiseModel(band_count)
        if (model.gru.input_size, model.gru.hidden_size, model.output.out_features) != (feature_dim, hidden_size, output_size):
            raise RuntimeError(f"Model dimension mismatch for {band_count} bands")
        gru_error = verify_gru_formula(model)
        results[str(band_count)] = {
            "tree_levels": levels,
            "feature_dim": feature_dim,
            "hidden_size": hidden_size,
            "output_size": output_size,
            "power_error": power_error,
            "mean_error": mean_error,
            "unit_gain_reconstruction_error": reconstruction_error,
            "gru_formula_max_error": gru_error,
        }
    print(json.dumps({"self_test": results}), flush=True)
    return results


def train(args: argparse.Namespace) -> None:
    os.environ.setdefault("CUBLAS_WORKSPACE_CONFIG", ":4096:8")
    import torch
    from torch.utils.data import DataLoader, TensorDataset

    cache_dir = args.data_dir.resolve()
    run_dir = args.run_dir.resolve()
    run_dir.mkdir(parents=True, exist_ok=True)
    random.seed(args.seed)
    np.random.seed(args.seed)
    torch.manual_seed(args.seed)
    if torch.cuda.is_available():
        torch.cuda.manual_seed_all(args.seed)
    torch.use_deterministic_algorithms(True)
    torch.backends.cudnn.deterministic = True
    torch.backends.cudnn.benchmark = False
    torch.set_num_threads(max(1, min(4, os.cpu_count() or 4)))
    device = torch.device("cuda" if args.device == "auto" and torch.cuda.is_available() else "cpu" if args.device == "auto" else args.device)
    samples = int(round(args.segment_seconds * SAMPLE_RATE))
    if samples <= 0 or samples % CONTROL_INTERVAL != 0:
        raise ValueError("Segment duration must produce a positive multiple of 64 samples")
    clean_root = cache_dir / "raw" / "LibriSpeech" / "LibriSpeech" / "dev-clean"
    speakers = sorted(path.name for path in clean_root.iterdir() if path.is_dir())
    if len(speakers) < args.train_speakers + args.val_speakers:
        raise RuntimeError(f"Only {len(speakers)} speakers available")
    shuffled = speakers.copy()
    random.Random(args.seed).shuffle(shuffled)
    val_speakers = sorted(shuffled[: args.val_speakers])
    train_speakers = sorted(shuffled[args.val_speakers : args.val_speakers + args.train_speakers])
    if set(train_speakers) & set(val_speakers):
        raise RuntimeError("Speaker leakage detected")
    train_clean = sorted(path for speaker in train_speakers for path in (clean_root / speaker).rglob("*.flac"))
    val_clean = sorted(path for speaker in val_speakers for path in (clean_root / speaker).rglob("*.flac"))
    if not train_clean or not val_clean:
        raise RuntimeError("No clean utterances found")
    noise_files = {name: prepare_noise(cache_dir, name) for name in NOISE_NAMES}
    workers = args.workers or min(8, os.cpu_count() or 4)
    print(f"Device={device}; train speakers={len(train_speakers)}, utterances={len(train_clean)}; val speakers={len(val_speakers)}, utterances={len(val_clean)}", flush=True)
    train_metadata = build_split(run_dir, "train", args.seed, 101_000, train_clean, noise_files, TRAIN_NOISES, args.train_examples, samples, args.synthetic_probability, workers, args.band_count)
    val_metadata = build_split(run_dir, "validation", args.seed, 909_000, val_clean, noise_files, VAL_NOISES, args.val_examples, samples, args.synthetic_probability, workers, args.band_count)
    feature_dir = run_dir / "features"

    def tensors(split: str):
        features = torch.from_numpy(np.load(feature_dir / f"{split}_features.npy"))
        masks = torch.from_numpy(np.load(feature_dir / f"{split}_masks.npy"))
        voice = torch.from_numpy(np.load(feature_dir / f"{split}_voice.npy"))
        return TensorDataset(features, masks, voice)

    generator = torch.Generator().manual_seed(args.seed + 77)
    train_loader = DataLoader(tensors("train"), batch_size=args.batch_size, shuffle=True, generator=generator, num_workers=0, pin_memory=device.type == "cuda")
    val_loader = DataLoader(tensors("validation"), batch_size=args.batch_size, shuffle=False, num_workers=0, pin_memory=device.type == "cuda")
    model = VoiceDenoiseModel(args.band_count).to(device)
    optimizer = torch.optim.Adam(model.parameters(), lr=args.learning_rate)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, T_max=args.epochs, eta_min=args.learning_rate * 0.1)
    best_loss = float("inf")
    best_epoch = 0
    history = []
    checkpoint_path = run_dir / "best.pt"
    for epoch in range(1, args.epochs + 1):
        started = time.time()
        train_values = evaluate_or_train(model, train_loader, device, optimizer, args.voice_weight)
        val_values = evaluate_or_train(model, val_loader, device, None, args.voice_weight)
        scheduler.step()
        record = {
            "epoch": epoch,
            "train_loss": float(train_values[0]),
            "train_mask_mse": float(train_values[1]),
            "train_voice_bce": float(train_values[2]),
            "validation_loss": float(val_values[0]),
            "validation_mask_mse": float(val_values[1]),
            "validation_voice_bce": float(val_values[2]),
            "learning_rate": optimizer.param_groups[0]["lr"],
            "seconds": time.time() - started,
        }
        history.append(record)
        print(json.dumps(record), flush=True)
        if val_values[0] < best_loss:
            best_loss = float(val_values[0])
            best_epoch = epoch
            save_checkpoint(checkpoint_path, {
                "model_state": {key: value.detach().cpu() for key, value in model.state_dict().items()},
                "epoch": epoch,
                "val_loss": best_loss,
                "original_validation": loss_metrics(val_values),
                "seed": args.seed,
                "train_speakers": train_speakers,
                "val_speakers": val_speakers,
                "config": vars(args),
            })
    if args.band_count == BAND_COUNT:
        export_validation = {"gru_formula_max_error": export_header(checkpoint_path, args.output_header.resolve())}
    else:
        export_validation = export_band_header(checkpoint_path, args.output_header.resolve(), args.band_count)
    metrics = {
        "band_count": args.band_count,
        "model_dimensions": model_dimensions(args.band_count),
        "best_epoch": best_epoch,
        "best_validation_loss": best_loss,
        "device": str(device),
        "torch_version": torch.__version__,
        "train_speakers": train_speakers,
        "validation_speakers": val_speakers,
        "train_utterance_pool": len(train_clean),
        "validation_utterance_pool": len(val_clean),
        "train_noise": TRAIN_NOISES,
        "validation_noise": VAL_NOISES,
        "train_dataset": train_metadata,
        "validation_dataset": val_metadata,
        "gru_formula_max_error": export_validation["gru_formula_max_error"],
        "export_validation": export_validation,
        "history": history,
    }
    (run_dir / "metrics.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
    print(f"Best checkpoint: {checkpoint_path}; best epoch={best_epoch}, validation loss={best_loss:.9f}", flush=True)


def hard_negative_improved(new: dict, old: dict) -> bool:
    keys = ("voice_prob_above_0_5", "mean_voice_prob", "mean_band_mask")
    no_worse = all(new[key] <= old[key] + 1e-12 for key in keys)
    old_score = sum(old[key] for key in keys)
    new_score = sum(new[key] for key in keys)
    return no_worse and new_score <= old_score * 0.95


def original_validation_acceptable(new: dict, old: dict, tolerance: float) -> bool:
    return all(new[key] <= old[key] * (1.0 + tolerance) for key in ("loss", "mask_mse", "voice_bce"))


def train_hard_negative(args: argparse.Namespace) -> None:
    os.environ.setdefault("CUBLAS_WORKSPACE_CONFIG", ":4096:8")
    import torch
    from torch.utils.data import ConcatDataset, DataLoader, Dataset

    cache_dir = args.data_dir.resolve()
    base_run_dir = args.base_run_dir.resolve()
    run_dir = args.run_dir.resolve()
    feature_run_dir = args.feature_run_dir.resolve() if args.feature_run_dir is not None else run_dir
    run_dir.mkdir(parents=True, exist_ok=True)
    random.seed(args.seed)
    np.random.seed(args.seed)
    torch.manual_seed(args.seed)
    if torch.cuda.is_available():
        torch.cuda.manual_seed_all(args.seed)
    torch.use_deterministic_algorithms(True)
    torch.backends.cudnn.deterministic = True
    torch.backends.cudnn.benchmark = False
    torch.set_num_threads(max(1, min(4, os.cpu_count() or 4)))
    device = torch.device("cuda" if args.device == "auto" and torch.cuda.is_available() else "cpu" if args.device == "auto" else args.device)
    samples = int(round(args.segment_seconds * SAMPLE_RATE))
    if samples <= 0 or samples % CONTROL_INTERVAL != 0:
        raise ValueError("Segment duration must produce a positive multiple of 64 samples")
    manifest = download_hard_negative_data(cache_dir)
    audio_dir = cache_dir / "raw" / "ESC-50" / "audio"
    train_sources = [audio_dir / clip["filename"] for clip in manifest["clips"] if clip["split"] == "train"]
    val_sources = [audio_dir / clip["filename"] for clip in manifest["clips"] if clip["split"] == "validation"]
    if set(train_sources) & set(val_sources):
        raise RuntimeError("Hard-negative source-file leakage detected")
    train_metadata = build_hard_negative_split(feature_run_dir, "train", args.seed, 303_000, train_sources, args.train_examples, samples, args.workers, args.band_count)
    val_metadata = build_hard_negative_split(feature_run_dir, "validation", args.seed, 404_000, val_sources, args.val_examples, samples, args.workers, args.band_count)

    original_train = load_feature_dataset(base_run_dir, "train")
    original_validation = load_feature_dataset(base_run_dir, "validation")
    hard_train = load_feature_dataset(feature_run_dir, "hard_train")
    hard_validation = load_feature_dataset(feature_run_dir, "hard_validation")

    class WeightedDataset(Dataset):
        def __init__(self, dataset, weight: float):
            self.dataset = dataset
            self.weight = weight

        def __len__(self):
            return len(self.dataset)

        def __getitem__(self, index):
            return (*self.dataset[index], self.weight)

    combined_train = ConcatDataset((WeightedDataset(original_train, 1.0), WeightedDataset(hard_train, args.hard_weight)))
    generator = torch.Generator().manual_seed(args.seed + 88)
    train_loader = DataLoader(combined_train, batch_size=args.batch_size, shuffle=True, generator=generator, num_workers=0, pin_memory=device.type == "cuda")
    original_val_loader = DataLoader(original_validation, batch_size=args.batch_size, shuffle=False, num_workers=0, pin_memory=device.type == "cuda")
    hard_val_loader = DataLoader(hard_validation, batch_size=args.batch_size, shuffle=False, num_workers=0, pin_memory=device.type == "cuda")
    base_checkpoint_path = base_run_dir / "best.pt"
    base_checkpoint = torch.load(base_checkpoint_path, map_location="cpu", weights_only=False)
    if base_checkpoint.get("config", {}).get("band_count", BAND_COUNT) != args.band_count:
        raise RuntimeError("Base checkpoint band count mismatch; independent band models cannot share weights")
    model = VoiceDenoiseModel(args.band_count).to(device)
    model.load_state_dict(base_checkpoint["model_state"])
    old_original = loss_metrics(evaluate_or_train(model, original_val_loader, device, None, args.voice_weight))
    old_hard = hard_negative_metrics(model, hard_val_loader, device, args.voice_weight)
    print(json.dumps({"old_original": old_original, "old_hard_negative": old_hard}), flush=True)
    output_header = args.output_header.resolve()
    old_header_hash = hashlib.sha256(output_header.read_bytes()).hexdigest() if output_header.is_file() else None
    optimizer = torch.optim.Adam(model.parameters(), lr=args.learning_rate)
    scheduler = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, T_max=args.epochs, eta_min=args.learning_rate * 0.1)
    best_score = float("inf")
    best_epoch = 0
    history = []
    best_checkpoint_path = run_dir / "best.pt"
    last_checkpoint_path = run_dir / "last.pt"
    for epoch in range(1, args.epochs + 1):
        started = time.time()
        train_values = train_weighted_epoch(model, train_loader, device, optimizer, args.voice_weight)
        original = loss_metrics(evaluate_or_train(model, original_val_loader, device, None, args.voice_weight))
        hard = hard_negative_metrics(model, hard_val_loader, device, args.voice_weight)
        scheduler.step()
        original_ok = original_validation_acceptable(original, old_original, args.max_original_regression)
        hard_ok = hard_negative_improved(hard, old_hard)
        hard_score = hard["voice_prob_above_0_5"] + hard["mean_voice_prob"] + hard["mean_band_mask"]
        record = {
            "epoch": epoch,
            "weighted_train_loss": float(train_values[0]),
            "original_validation": original,
            "hard_negative_validation": hard,
            "original_acceptable": original_ok,
            "hard_negative_improved": hard_ok,
            "learning_rate": optimizer.param_groups[0]["lr"],
            "seconds": time.time() - started,
        }
        history.append(record)
        print(json.dumps(record), flush=True)
        payload = {
            "model_state": {key: value.detach().cpu() for key, value in model.state_dict().items()},
            "epoch": epoch,
            "val_loss": original["loss"],
            "seed": args.seed,
            "base_checkpoint": str(base_checkpoint_path),
            "original_validation": original,
            "hard_negative_validation": hard,
            "config": vars(args),
        }
        save_checkpoint(last_checkpoint_path, payload)
        if original_ok and hard_ok and hard_score < best_score:
            best_score = hard_score
            best_epoch = epoch
            save_checkpoint(best_checkpoint_path, payload)
    selected_checkpoint_path = best_checkpoint_path if best_epoch > 0 else last_checkpoint_path
    selected_checkpoint = torch.load(selected_checkpoint_path, map_location="cpu", weights_only=False)
    model.load_state_dict(selected_checkpoint["model_state"])
    new_original = loss_metrics(evaluate_or_train(model, original_val_loader, device, None, args.voice_weight))
    new_hard = hard_negative_metrics(model, hard_val_loader, device, args.voice_weight)
    original_ok = original_validation_acceptable(new_original, old_original, args.max_original_regression)
    hard_ok = hard_negative_improved(new_hard, old_hard)
    accepted = best_epoch > 0 and original_ok and hard_ok
    candidate_header = run_dir / "VoiceDenoiseModelWeights.candidate.h"
    if args.band_count == BAND_COUNT:
        export_validation = {"gru_formula_max_error": export_header(selected_checkpoint_path, candidate_header)}
    else:
        export_validation = export_band_header(selected_checkpoint_path, candidate_header, args.band_count)
    if accepted:
        shutil.copyfile(candidate_header, output_header)
        if hashlib.sha256(output_header.read_bytes()).hexdigest() != hashlib.sha256(candidate_header.read_bytes()).hexdigest():
            raise RuntimeError("Accepted header copy mismatch")
    elif old_header_hash is not None and hashlib.sha256(output_header.read_bytes()).hexdigest() != old_header_hash:
        raise RuntimeError("Rejected candidate modified the existing model header")
    source_counts = {
        split: {category: sum(clip["split"] == split and clip["category"] == category for clip in manifest["clips"]) for category in HARD_NEGATIVE_CATEGORIES}
        for split in ("train", "validation")
    }
    metrics = {
        "accepted": accepted,
        "band_count": args.band_count,
        "model_dimensions": model_dimensions(args.band_count),
        "selection_rule": f"All original validation losses <= old * {1.0 + args.max_original_regression}; all three hard-negative metrics no worse and their sum improves by at least 5%",
        "device": str(device),
        "base_checkpoint": str(base_checkpoint_path),
        "selected_checkpoint": str(selected_checkpoint_path),
        "best_epoch": best_epoch,
        "old_header_sha256": old_header_hash,
        "new_header_sha256": hashlib.sha256(output_header.read_bytes()).hexdigest() if output_header.is_file() else None,
        "source_dataset": manifest["dataset"],
        "source_url": manifest["source_url"],
        "source_counts": source_counts,
        "train_dataset": train_metadata,
        "validation_dataset": val_metadata,
        "training_config": {
            "seed": args.seed,
            "epochs": args.epochs,
            "batch_size": args.batch_size,
            "learning_rate": args.learning_rate,
            "hard_negative_weight": args.hard_weight,
            "voice_weight": args.voice_weight,
            "original_examples": len(original_train),
            "hard_negative_examples": len(hard_train),
        },
        "old_original_validation": old_original,
        "new_original_validation": new_original,
        "old_hard_negative": old_hard,
        "new_hard_negative": new_hard,
        "gru_formula_max_error": export_validation["gru_formula_max_error"],
        "export_validation": export_validation,
        "history": history,
    }
    (run_dir / "metrics.json").write_text(json.dumps(metrics, indent=2), encoding="utf-8")
    print(json.dumps({
        "accepted": accepted,
        "selected_checkpoint": str(selected_checkpoint_path),
        "old_original": old_original,
        "new_original": new_original,
        "old_hard_negative": old_hard,
        "new_hard_negative": new_hard,
    }), flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(description="Train the zero-added-latency MiniMixer causal denoiser")
    subparsers = parser.add_subparsers(dest="command", required=True)
    download_parser = subparsers.add_parser("download")
    download_parser.add_argument("--cache-dir", type=Path, default=DEFAULT_CACHE)
    train_parser = subparsers.add_parser("train")
    train_parser.add_argument("--data-dir", type=Path, default=DEFAULT_CACHE)
    train_parser.add_argument("--run-dir", type=Path, default=DEFAULT_CACHE / "runs" / "first")
    train_parser.add_argument("--band-count", type=int, choices=tuple(BAND_CONFIG), default=BAND_COUNT)
    train_parser.add_argument("--output-header", type=Path, default=DEFAULT_HEADER)
    train_parser.add_argument("--seed", type=int, default=20261210)
    train_parser.add_argument("--train-speakers", type=int, default=24)
    train_parser.add_argument("--val-speakers", type=int, default=8)
    train_parser.add_argument("--train-examples", type=int, default=2048)
    train_parser.add_argument("--val-examples", type=int, default=256)
    train_parser.add_argument("--segment-seconds", type=float, default=2.0)
    train_parser.add_argument("--synthetic-probability", type=float, default=0.25)
    train_parser.add_argument("--workers", type=int, default=8)
    train_parser.add_argument("--epochs", type=int, default=30)
    train_parser.add_argument("--batch-size", type=int, default=32)
    train_parser.add_argument("--learning-rate", type=float, default=1e-3)
    train_parser.add_argument("--voice-weight", type=float, default=0.2)
    train_parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="auto")
    hard_download_parser = subparsers.add_parser("download-hard-negative")
    hard_download_parser.add_argument("--cache-dir", type=Path, default=DEFAULT_CACHE)
    hard_parser = subparsers.add_parser("train-hard-negative")
    hard_parser.add_argument("--data-dir", type=Path, default=DEFAULT_CACHE)
    hard_parser.add_argument("--base-run-dir", type=Path, default=DEFAULT_CACHE / "runs" / "first")
    hard_parser.add_argument("--run-dir", type=Path, default=DEFAULT_CACHE / "runs" / "hard_negative")
    hard_parser.add_argument("--band-count", type=int, choices=tuple(BAND_CONFIG), default=BAND_COUNT)
    hard_parser.add_argument("--feature-run-dir", type=Path, default=None)
    hard_parser.add_argument("--output-header", type=Path, default=DEFAULT_HEADER)
    hard_parser.add_argument("--seed", type=int, default=20261211)
    hard_parser.add_argument("--train-examples", type=int, default=2048)
    hard_parser.add_argument("--val-examples", type=int, default=256)
    hard_parser.add_argument("--segment-seconds", type=float, default=2.0)
    hard_parser.add_argument("--workers", type=int, default=8)
    hard_parser.add_argument("--epochs", type=int, default=15)
    hard_parser.add_argument("--batch-size", type=int, default=32)
    hard_parser.add_argument("--learning-rate", type=float, default=5e-5)
    hard_parser.add_argument("--hard-weight", type=float, default=2.0)
    hard_parser.add_argument("--voice-weight", type=float, default=0.2)
    hard_parser.add_argument("--max-original-regression", type=float, default=0.05)
    hard_parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="auto")
    export_parser = subparsers.add_parser("export")
    export_parser.add_argument("--checkpoint", type=Path, required=True)
    export_parser.add_argument("--band-count", type=int, choices=tuple(BAND_CONFIG), default=BAND_COUNT)
    export_parser.add_argument("--output-header", type=Path, default=DEFAULT_HEADER)
    subparsers.add_parser("self-test")
    args = parser.parse_args()
    if args.command == "download":
        download_data(args.cache_dir.resolve())
    elif args.command == "train":
        train(args)
    elif args.command == "download-hard-negative":
        download_hard_negative_data(args.cache_dir.resolve())
    elif args.command == "train-hard-negative":
        train_hard_negative(args)
    elif args.command == "export":
        if args.band_count == BAND_COUNT:
            export_header(args.checkpoint.resolve(), args.output_header.resolve())
        else:
            export_band_header(args.checkpoint.resolve(), args.output_header.resolve(), args.band_count)
    else:
        self_test()


if __name__ == "__main__":
    main()

"""render.py — drive the headless VST2 host under Wine and collect WAVs.

Everything in here is black-box: it starts a process, gives it MIDI and parameter
values on the command line, and reads back the WAV it wrote. It does not read,
decode or depend on the plugin's own bytes in any way.
"""
from __future__ import annotations

import os
import shutil
import subprocess
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Tuple


@dataclass
class HostConfig:
    """Where the host, the plugin and Wine are."""
    wine: str                      # path to the wine binary
    wine_prefix: str               # WINEPREFIX
    host_exe: str                  # vsthost.exe (32-bit)
    plugin: str                    # ProteusVX.dll
    work_dir: str                  # cwd for the render; WAVs land here
    sample_rate: float = 48000.0
    block_size: int = 512
    timeout_s: int = 180
    chunk: Optional[str] = None    # optional saved plugin state to restore
    env_extra: Dict[str, str] = field(default_factory=dict)

    def env(self) -> Dict[str, str]:
        e = dict(os.environ)
        e["WINEPREFIX"] = self.wine_prefix
        e.setdefault("WINEDEBUG", "-all")
        e.update(self.env_extra)
        return e


@dataclass
class RenderSpec:
    out_name: str
    note: int = 60
    velocity: int = 100
    channel: int = 0
    program: Optional[int] = None
    ccs: Sequence[Tuple[int, int]] = ()      # (cc number, value 0-127)
    params: Sequence[Tuple[int, float]] = () # (vst param index, 0..1)
    pre_ms: int = 200
    note_ms: int = 2500
    tail_ms: int = 300


class RenderError(RuntimeError):
    pass


def render(cfg: HostConfig, spec: RenderSpec) -> Tuple[str, float]:
    """Render one note. Returns (wav path, peak amplitude).

    The host prints `peak=` so silence is detectable without opening the file;
    a silent render almost always means no bank is loaded, not a filter that
    happens to reject everything, and it must not be fitted as if it were data.
    """
    out_path = os.path.join(cfg.work_dir, spec.out_name)
    argv = [cfg.wine, os.path.basename(cfg.host_exe),
            "--plugin", cfg.plugin,
            "--out", spec.out_name,
            "--sr", str(int(cfg.sample_rate)),
            "--block", str(cfg.block_size),
            "--note", str(spec.note),
            "--vel", str(spec.velocity),
            "--chan", str(spec.channel),
            "--pre-ms", str(spec.pre_ms),
            "--note-ms", str(spec.note_ms),
            "--tail-ms", str(spec.tail_ms)]
    if cfg.chunk:
        argv += ["--chunk", cfg.chunk]
    if spec.program is not None:
        argv += ["--program", str(spec.program)]
    for num, val in spec.ccs:
        argv += ["--cc", f"{spec.channel}:{num}={val}"]
    for idx, val in spec.params:
        argv += ["--param", f"{idx}={val}"]

    if not os.path.exists(os.path.join(cfg.work_dir, os.path.basename(cfg.host_exe))):
        shutil.copy2(cfg.host_exe, cfg.work_dir)

    try:
        proc = subprocess.run(argv, cwd=cfg.work_dir, env=cfg.env(),
                              capture_output=True, text=True, timeout=cfg.timeout_s)
    except subprocess.TimeoutExpired as exc:
        raise RenderError(f"render timed out after {cfg.timeout_s}s: {spec.out_name}") from exc

    peak = 0.0
    for line in proc.stdout.splitlines():
        if line.startswith("frames=") and "peak=" in line:
            for tok in line.split():
                if tok.startswith("peak="):
                    peak = float(tok.split("=", 1)[1])
    if proc.returncode != 0 or not os.path.exists(out_path):
        raise RenderError(
            f"host failed (rc={proc.returncode}) for {spec.out_name}\n"
            f"stdout: {proc.stdout[-800:]}\nstderr: {proc.stderr[-800:]}")
    return out_path, peak


def probe(cfg: HostConfig) -> str:
    """Return the host's --probe output: identity, parameters, programs."""
    argv = [cfg.wine, os.path.basename(cfg.host_exe),
            "--plugin", cfg.plugin, "--probe"]
    if not os.path.exists(os.path.join(cfg.work_dir, os.path.basename(cfg.host_exe))):
        shutil.copy2(cfg.host_exe, cfg.work_dir)
    proc = subprocess.run(argv, cwd=cfg.work_dir, env=cfg.env(),
                          capture_output=True, text=True, timeout=cfg.timeout_s)
    if proc.returncode != 0:
        raise RenderError(f"probe failed: {proc.stderr[-800:]}")
    return proc.stdout

"""emit.py — write fitted frames as resources/zplane/<filter>.json.

The field names and value conventions here are exactly the fields of
`FilterModel` in src/core/include/proteus/FilterModel.h. That is the whole point
of the exercise: the engine treats frames as loadable data, so a fitted file
replaces a hand-designed guess without a line of DSP changing.

ON refHz / freqSpanOct FOR A MEASURED MODEL
-------------------------------------------
A hand-designed model splits Freq's effect in two: `freqSpanOct` shifts the base
frequency, and `morphDepth` walks the morph. A measured model does not need the
split, and should not invent one. Frame A IS the response at Freq = 0 and frame B
IS the response at Freq = max, so every frequency shift the filter performs is
already inside the two frames' freqRatios. Emitting freqSpanOct = 0 with
morphDepth = 1 says that honestly. Putting a non-zero span in as well would apply
the frequency sweep twice.
"""
from __future__ import annotations

import json
import os
from dataclasses import asdict
from typing import Any, Dict, Optional

from .model import ModelFrame


def frame_to_json(frame: ModelFrame) -> Dict[str, Any]:
    return {"s": [
        {"freqRatio": round(s.freqRatio, 9),
         "q":         round(s.q, 9),
         "mLP":       round(s.mLP, 9),
         "mBP":       round(s.mBP, 9),
         "mHP":       round(s.mHP, 9),
         "gain":      round(s.gain, 9)}
        for s in frame.s]}


def build_model_json(*, name: str, index: int, cls: str, poles: int,
                     sections: int, parallel: bool,
                     frame_a: ModelFrame, frame_b: ModelFrame,
                     fit_error_db: float, makeup_db: float,
                     measurement: Optional[Dict[str, Any]] = None,
                     in_loop_saturation: bool = False,
                     input_drive: float = 0.0,
                     ref_hz: float = 1000.0) -> Dict[str, Any]:
    return {
        "name": name,
        "id": index,
        "class": cls,
        "poles": poles,
        "sections": sections,
        "topology": "Parallel" if parallel else "Series",

        "inLoopSaturation": bool(in_loop_saturation),
        "inputDrive": float(input_drive),

        "refHz": float(ref_hz),
        "freqSpanOct": 0.0,     # see the note at the top of this file
        "freqCenter01": 0.5,
        "morphOffset": 0.0,
        "morphDepth": 1.0,

        "makeupGainDb": round(float(makeup_db), 4),
        "provenance": "Fitted",
        "fitErrorDb": round(float(fit_error_db), 4),

        "a": frame_to_json(frame_a),
        "b": frame_to_json(frame_b),

        # Kept so a number in this file can always be traced to the render that
        # produced it. QA should be able to ask "measured how?" and get an answer.
        "measurement": measurement or {},
    }


def write_model_json(path: str, doc: Dict[str, Any]) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")

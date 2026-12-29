#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Regenerate the seed corpora in tests/fuzz/corpus.

document/  Project documents. File names are "<expected>--<description>.json", where <expected>
           is "valid" (must load), a load error name (for example "invalid") or
           "decode.<decode error name>" (for example "decode.duplicate_key"). The corpus test
           checks every file against its expected result, and the fuzz targets use the files as
           seeds.
bundle_path/  One bundle path per file, "<expected>--<description>.txt", where <expected> is
           "valid" or a path error name.

Run with:  python -I tests/fuzz/make_corpus.py
"""

from __future__ import annotations

import copy
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parent / "corpus"


def base_document() -> dict:
    return {
        "format": "handuphase.project",
        "schema": 1,
        "minReader": 1,
        "writer": "handuPHASE 0.0.0",
        "project": {
            "id": "prj1",
            "name": "Corpus",
            "sampleRate": 48000,
            "ticksPerQuarter": 960,
            "tempo": {"bpm": 120.0, "numerator": 4, "denominator": 4},
            "media": [
                {
                    "id": "med1",
                    "location": "bundle",
                    "path": "media/recorded/take.wav",
                    "size": 1000,
                    "lengthSamples": "48000",
                    "sampleRate": 48000,
                    "sha256": "",
                }
            ],
            "tracks": [
                {
                    "id": "bus1", "name": "Bus", "kind": "bus", "gain": 1.0, "pan": 0.0,
                    "mute": False, "solo": False, "output": "", "plugins": [], "clips": [],
                    "automation": [],
                },
                {
                    "id": "trk1", "name": "Audio", "kind": "audio", "gain": 0.5, "pan": -0.25,
                    "mute": False, "solo": False, "output": "bus1", "plugins": [],
                    "clips": [
                        {
                            "id": "clp1", "name": "Take", "kind": "audio", "start": 0,
                            "length": 3840, "media": "med1", "sourceOffset": "0",
                        }
                    ],
                    "automation": [
                        {"id": "lan1", "target": "gain",
                         "points": [{"time": 0, "value": 0.0}, {"time": 960, "value": 1.0}]}
                    ],
                },
                {
                    "id": "trk2", "name": "Keys", "kind": "instrument", "gain": 1.0, "pan": 0.0,
                    "mute": False, "solo": False, "output": "",
                    "plugins": [
                        {"id": "plg1", "plugin": "org.example.synth", "name": "Synth",
                         "bypass": False, "state": {"storage": "none"}}
                    ],
                    "clips": [
                        {
                            "id": "clp2", "name": "Pattern", "kind": "midi", "start": 0,
                            "length": 3840,
                            "notes": [
                                {"time": 0, "duration": 480, "key": 60, "velocity": 100},
                                {"time": 480, "duration": 480, "key": 64, "velocity": 90},
                            ],
                        }
                    ],
                    "automation": [],
                },
            ],
        },
    }


def dumps(doc: object) -> bytes:
    return json.dumps(doc, indent=2, ensure_ascii=False).encode("utf-8") + b"\n"


def variants() -> dict[str, bytes]:
    out: dict[str, bytes] = {}
    base = base_document()
    text = dumps(base)

    def edit(name: str, change) -> None:
        doc = copy.deepcopy(base)
        change(doc)
        out[name] = dumps(doc)

    def tracks(doc):
        return doc["project"]["tracks"]

    out["valid--minimal"] = text
    edit("valid--extensions", lambda d: (d.__setitem__("x.future", {"a": [1, {"b": None}]}),
                                         tracks(d)[1].__setitem__("x.colour", "#ff0000")))
    edit("valid--unknown-track-kind",
         lambda d: tracks(d).append({"id": "trk9", "kind": "video", "frames": [1, 2]}))
    edit("valid--newer-schema-read-only", lambda d: d.__setitem__("schema", 2))

    # Decoder rejections.
    out["decode.syntax--truncated"] = text[: len(text) // 2]
    out["decode.syntax--trailing-content"] = text + b"{}"
    out["decode.syntax--comment"] = b"// note\n" + text
    out["decode.syntax--single-quotes"] = b"{'format': 'handuphase.project'}"
    out["decode.syntax--nan"] = text.replace(b'"gain": 0.5', b'"gain": NaN')
    out["decode.syntax--invalid-utf8"] = text.replace(b'"Keys"', b'"K\xc3\x28ys"')
    out["decode.syntax--overlong-utf8"] = text.replace(b'"Keys"', b'"K\xc0\xafys"')
    out["decode.syntax--encoded-surrogate"] = text.replace(b'"Keys"', b'"K\xed\xa0\x80ys"')
    out["decode.syntax--lone-surrogate-escape"] = text.replace(b'"Keys"', b'"K\\ud800ys"')
    out["decode.syntax--raw-control-character"] = text.replace(b'"Keys"', b'"K\x01ys"')
    out["decode.syntax--empty"] = b""
    out["decode.duplicate_key--track-member"] = text.replace(
        b'"name": "Keys",', b'"name": "Keys",\n      "name": "Again",')
    out["decode.too_deep--extension-nesting"] = text.replace(
        b'"format"', b'"x.deep": ' + b"[" * 100 + b"]" * 100 + b',\n  "format"', 1)
    doc = copy.deepcopy(base)
    tracks(doc)[1]["clips"][0]["start"] = 123454321
    out["decode.number_range--integer-above-int64"] = dumps(doc).replace(b"123454321", b"9223372036854775808")
    out["decode.number_range--float-overflow"] = text.replace(b'"bpm": 120.0', b'"bpm": 1e999')

    # Header and structure.
    out["not_a_project--array-root"] = b"[1, 2, 3]\n"
    edit("not_a_project--wrong-format", lambda d: d.__setitem__("format", "other"))
    edit("bad_header--schema-string", lambda d: d.__setitem__("schema", "1"))
    edit("bad_header--min-reader-above-schema", lambda d: d.__setitem__("minReader", 3))
    edit("too_new--min-reader", lambda d: (d.__setitem__("schema", 99), d.__setitem__("minReader", 99)))
    edit("schema--gain-is-a-string", lambda d: tracks(d)[1].__setitem__("gain", "loud"))
    edit("schema--missing-tracks", lambda d: d["project"].pop("tracks"))
    edit("schema--note-key-200", lambda d: tracks(d)[2]["clips"][0]["notes"][0].__setitem__("key", 200))
    edit("schema--samples-as-number", lambda d: d["project"]["media"][0].__setitem__("lengthSamples", 48000))
    edit("limits--name-too-long", lambda d: tracks(d)[1].__setitem__("name", "n" * 2000))

    # Content.
    edit("invalid--duplicate-id", lambda d: tracks(d)[2].__setitem__("id", "trk1"))
    edit("invalid--media-path-traversal",
         lambda d: d["project"]["media"][0].__setitem__("path", "media/../../outside.wav"))
    edit("invalid--media-path-absolute",
         lambda d: d["project"]["media"][0].__setitem__("path", "/etc/outside.wav"))
    edit("invalid--media-path-drive",
         lambda d: d["project"]["media"][0].__setitem__("path", "C:/outside.wav"))
    edit("invalid--media-path-backslash",
         lambda d: d["project"]["media"][0].__setitem__("path", "media\\..\\outside.wav"))
    edit("invalid--media-path-device", lambda d: d["project"]["media"][0].__setitem__("path", "media/CON"))
    edit("invalid--media-path-stream",
         lambda d: d["project"]["media"][0].__setitem__("path", "media/take.wav:stream"))
    edit("invalid--routing-loop", lambda d: tracks(d)[0].__setitem__("output", "bus1"))
    edit("invalid--unknown-media", lambda d: tracks(d)[1]["clips"][0].__setitem__("media", "med9"))
    edit("limits--clip-beyond-timeline", lambda d: tracks(d)[1]["clips"][0].__setitem__("start", 2 ** 62))
    edit("invalid--nul-in-name", lambda d: tracks(d)[1].__setitem__("name", "a\u0000b"))
    edit("invalid--automation-not-increasing",
         lambda d: tracks(d)[1]["automation"][0]["points"][1].__setitem__("time", 0))
    return out


PATHS = {
    "valid--simple": "media/recorded/take 1.wav",
    "valid--unicode": "media/imported/\u00e9t\u00e9 \u266b.flac",
    "valid--dotfile": ".lock",
    "dot_component--parent": "media/../x",
    "dot_component--leading-parent": "../x",
    "dot_component--current": "./x",
    "absolute--slash": "/etc/passwd",
    "absolute--drive": "C:/Windows",
    "absolute--backslash": "\\\\server\\share",
    "forbidden_character--backslash": "media\\x.wav",
    "forbidden_character--stream": "media/x.wav:stream",
    "forbidden_character--wildcard": "media/*.wav",
    "empty_component--double-slash": "media//x.wav",
    "empty_component--trailing-slash": "media/",
    "reserved_name--con": "media/con",
    "reserved_name--nul-extension": "media/NUL.txt",
    "reserved_name--com-superscript": "media/COM\u00b9",
    "reserved_name--lpt9": "lpt9.wav",
    "trailing_dot_or_space--dot": "media/x.wav.",
    "trailing_dot_or_space--space": "media/x.wav ",
    "short_name_alias--tilde": "media/PROGRA~1",
    "control_character--tab": "media/a\tb",
}


def main() -> int:
    doc_dir = ROOT / "document"
    path_dir = ROOT / "bundle_path"
    for folder in (doc_dir, path_dir):
        folder.mkdir(parents=True, exist_ok=True)
        for old in folder.iterdir():
            old.unlink()
    for name, data in variants().items():
        (doc_dir / f"{name}.json").write_bytes(data)
    for name, path in PATHS.items():
        (path_dir / f"{name}.txt").write_bytes(path.encode("utf-8"))
    print(f"wrote {len(variants())} documents and {len(PATHS)} paths under {ROOT}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Builds resources/interactive/bandersnatch.json, the branching map Marquee
plays Black Mirror: Bandersnatch with, from the BandersnatchInteractive
project's data files (github.com/mohetios/BandersnatchInteractive, MIT; see
THIRD_PARTY_NOTICES.md).

usage: scripts/bandersnatch-map.py <dir with bandersnatch.js, SegmentMap.js, en.js> [output]

The inputs are the files that project ships: `bandersnatch.js` (Netflix's
`interactiveVideoMoments` for title 80988062), `SegmentMap.js` (segment times
on the 5:12:14 all-segments master) and `en.js` (the English choice labels).
The output keeps only what playback reads: segments, their moments, the
preconditions, the segment groups, the initial state and the labels. Artwork
URLs, layouts and tracking data are dropped; the app never goes online for
this film. The script is deterministic, so running it again on the same
inputs reproduces the committed file byte for byte.
"""

import json
import re
import sys
from pathlib import Path


def load_js(path: Path, name: str):
    text = path.read_text(encoding="utf-8-sig").strip()
    text = re.sub(r"^\s*(var\s+)?" + re.escape(name) + r"\s*=\s*", "", text).rstrip(";")
    return json.loads(text)


def user_state(impression):
    """The persistent variables an impression sets, or None."""
    if not impression or impression.get("type") != "userState":
        return None
    persistent = (impression.get("data") or {}).get("persistent") or {}
    return dict(persistent) if persistent else None


def convert(inputs: Path):
    segment_map = load_js(inputs / "SegmentMap.js", "SegmentMap")
    raw = load_js(inputs / "bandersnatch.js", "bandersnatch")
    labels = load_js(inputs / "en.js", "en")
    video = raw["videos"]["80988062"]["interactiveVideoMoments"]["value"]
    choice_points = video["choicePointNavigatorMetadata"]["choicePointsMetadata"]["choicePoints"]

    segments = {}
    for segment_id, segment in segment_map["segments"].items():
        out = {"start": segment["startTimeMs"]}
        if "endTimeMs" in segment:
            out["end"] = segment["endTimeMs"]
        if segment.get("defaultNext"):
            out["defaultNext"] = segment["defaultNext"]
        if segment.get("credits"):
            out["credits"] = True
        if segment.get("storyEnd"):
            out["storyEnd"] = True
        moments = []
        for moment in video["momentsBySegment"].get(segment_id, []):
            kind = moment["type"]
            m = {"start": moment["startMs"], "end": moment["endMs"]}
            if kind in ("scene:cs_bs", "scene:interstitialPostPlay_v2", "scene:cs_bs_phone"):
                m["kind"] = "code" if kind == "scene:cs_bs_phone" else "choice"
                m["display"] = moment["uiDisplayMS"]
                m["hide"] = moment["uiHideMS"]
                m["default"] = moment["defaultChoiceIndex"]
                # Netflix's postplay scenes (the endings' "go back" and
                # credits offers) jump the moment a choice is made; every
                # other scene plays out its segment first.
                if not moment["config"].get("disableImmediateSceneTransition", False):
                    m["immediate"] = True
                if moment.get("id") in choice_points:
                    m["question"] = choice_points[moment["id"]].get("description", "")
                if kind == "scene:cs_bs_phone":
                    m["code"] = moment["inputConfig"]["sequence"]
                choices = []
                for choice in moment["choices"]:
                    c = {"id": choice["id"]}
                    label = labels.get(segment_id, {}).get(choice["id"]) or choice.get("text")
                    if label:
                        c["label"] = label
                    if choice.get("segmentId"):
                        c["segment"] = choice["segmentId"]
                    if choice.get("sg"):
                        c["group"] = choice["sg"]
                    state = user_state(choice.get("impressionData"))
                    if state:
                        c["impression"] = state
                    if choice.get("optionType") == "credits":
                        c["credits"] = True
                    choices.append(c)
                m["choices"] = choices
            elif kind == "notification:playbackImpression":
                m["kind"] = "impression"
            elif kind == "notification:action" and moment["action"]["type"] == "exitToPostPlay":
                m["kind"] = "exit"
            else:
                raise SystemExit(f"unknown moment type {kind} in {segment_id}")
            if moment.get("precondition") is not None:
                m["precondition"] = moment["precondition"]
            state = user_state(moment.get("impressionData"))
            if state:
                m["impression"] = state
            moments.append(m)
        if moments:
            out["moments"] = moments
        segments[segment_id] = out

    return {
        # The map is derived from that project's files; its MIT notice is in
        # THIRD_PARTY_LICENSES.md.
        "source": "https://github.com/mohetios/BandersnatchInteractive",
        "license": "MIT (THIRD_PARTY_LICENSES.md)",
        "title": "Black Mirror: Bandersnatch",
        # How the library names the film, and the length of the one file the
        # map's times are measured on.
        "match": {
            "titles": ["Black Mirror Bandersnatch", "Bandersnatch"],
            "year": 2018,
            "durationMs": 18734240,
        },
        # The length a typical path through the story runs, shown in place of
        # the five hours of the file.
        "nominalDurationMs": 90 * 60 * 1000,
        "initialSegment": segment_map["initialSegment"],
        "initialState": video["stateHistory"],
        "preconditions": video["preconditions"],
        "segmentGroups": video["segmentGroups"],
        "segments": segments,
    }


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    inputs = Path(sys.argv[1])
    output = Path(sys.argv[2]) if len(sys.argv) > 2 else (
        Path(__file__).resolve().parent.parent / "resources" / "interactive" / "bandersnatch.json")
    data = convert(inputs)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(data, indent=1, sort_keys=True, ensure_ascii=False) + "\n",
                      encoding="utf-8")


if __name__ == "__main__":
    main()

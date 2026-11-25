#!/usr/bin/env python3
"""Writes a synthetic stand-in for the Bandersnatch all-segments master.

usage: scripts/bandersnatch-synthetic-master.py <output.mkv>

The file is as long as the real master (5:12:14.24) and each frame shows the
file time and the story segment it belongs to, from
resources/interactive/bandersnatch.json, so a run of the branching player
(tst_story_playback's capture case, or the app itself) can be checked without
the film. Name it "Black Mirror Bandersnatch (2018).mkv" inside a folder of the
same name under a Movies root. It is low-rate video (5 fps, 640x360) with a
tone for sound; making it takes a few minutes and about 400 MB.
"""

import json
import pathlib
import subprocess
import sys
import tempfile

REPO = pathlib.Path(__file__).resolve().parent.parent
FONT = "/usr/share/fonts/TTF/DejaVuSans.ttf"
BOLD_FONT = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"


def timestamp(ms: int) -> str:
    centiseconds = ms // 10
    hours, centiseconds = divmod(centiseconds, 360000)
    minutes, centiseconds = divmod(centiseconds, 6000)
    seconds, centiseconds = divmod(centiseconds, 100)
    return f"{hours}:{minutes:02d}:{seconds:02d}.{centiseconds:02d}"


def segment_titles(film: dict) -> str:
    """An ASS script that names the segment playing at the top of each frame."""
    end_of_file = film["match"]["durationMs"]
    lines = [
        "[Script Info]", "ScriptType: v4.00+", "PlayResX: 640", "PlayResY: 360", "",
        "[V4+ Styles]",
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour,"
        " BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle,"
        " BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding",
        "Style: Segment,DejaVu Sans,30,&H004CA8C9,&H000000FF,&H00000000,&H00000000,1,0,0,0,"
        "100,100,0,0,1,2,0,8,10,10,40,1",
        "", "[Events]",
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text",
    ]
    segments = sorted(film["segments"].items(), key=lambda item: item[1]["start"])
    for segment_id, segment in segments:
        end = segment.get("end", end_of_file)
        lines.append(f"Dialogue: 0,{timestamp(segment['start'])},{timestamp(end)},"
                     f"Segment,,0,0,0,,SEGMENT {segment_id}")
    return "\n".join(lines) + "\n"


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    output = sys.argv[1]
    film = json.loads((REPO / "resources/interactive/bandersnatch.json").read_text("utf-8"))
    seconds = f"{film['match']['durationMs'] / 1000:.2f}"
    with tempfile.TemporaryDirectory() as scratch:
        titles = pathlib.Path(scratch) / "segments.ass"
        titles.write_text(segment_titles(film), "utf-8")
        video_filter = (
            f"subtitles={titles},"
            f"drawtext=fontfile={BOLD_FONT}:text='%{{pts\\:hms}}':"
            "fontcolor=white:fontsize=56:x=(w-tw)/2:y=(h-th)/2,"
            f"drawtext=fontfile={FONT}:text='SYNTHETIC ALL-SEGMENTS MASTER':"
            "fontcolor=0x9b8fb0:fontsize=18:x=(w-tw)/2:y=h/2+48")
        subprocess.run([
            "ffmpeg", "-v", "error", "-y",
            "-f", "lavfi", "-i", f"color=c=0x1d2b53:s=640x360:r=5:d={seconds}",
            "-f", "lavfi", "-i", f"sine=f=330:d={seconds}",
            "-vf", video_filter,
            "-c:v", "libx264", "-preset", "ultrafast", "-g", "10",
            "-c:a", "aac", "-b:a", "24k", "-shortest", output,
        ], check=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())

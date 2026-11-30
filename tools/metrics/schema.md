# File contracts read by tw_metrics

## run.json (quality run, written by `tw-bench quality`)

`schema` 1, `kind` "quality", `engine`, `engine_options`, `width`, `height`, `source_fps` {num, den},
`clip` {`name`, `sha256`}, `pairs` N, `frames` [{`k`, `status` "ok"|"hold", `reason`}], `driver`,
`adapter`, `guard_log`, `git_commit`. `clip.sha256` is the SHA-256 of the reference clip FILE; `score`
recomputes it and refuses a different file. `generated.mkv` sits next to `run.json`. No absolute
paths, no user names.

## scores.json (written by `score`)

Carries `engine`, `clip` {name, sha256}, `group`, `held_out`, `clip_kind` ("synthetic"|"real"),
`width`, `height`, `source_fps`, `pairs`, `summary`, `frames`. `report` compares two engines on a
clip only if sha256, width, height, source_fps and pairs are equal.

## manifest.json

`{"clips": {NAME: {"group", "held_out", "kind", "info"}}}`. With `report --manifest`, the held-out
set is the manifest's; a scores file whose `held_out` disagrees is an error.

## Timing file (written by `tw-bench timing`, one per run)

| field | meaning |
|---|---|
| `engine`, `rate` | engine name; pairs per second (30 = target 1, 60 = target 2) |
| `load` | "free", "60" or "90" (synthetic GPU load, percent) |
| `width`, `height`, `format`, `seconds` | picture size, "rgba8"/"nv12", run length |
| `mode` | "paced" or "max" (max never counts for the rule) |
| `valid`, `reason` | false for a run refused, aborted or marked invalid by the guard/series |
| `summary.expected_pairs` | pairs the run should have delivered |
| `summary.delivered` | pairs delivered |
| `summary.late` | delivered after the deadline |
| `summary.busy`, `summary.full` | pairs the session refused as busy or full |
| `summary.missed_feed` | feed deadlines the bench itself missed |
| `summary.no_result` | expected pairs with no result at all |
| `summary.engine_hold` | pairs the engine itself chose to hold (reported apart, not a miss) |
| `summary.feed_to_ready_ms` | `p50`, `p95`, `p99`, `max` and `includes_all_pairs` |
| `vram.session_mb`, `vram.process_peak_mb` | what the library and engine take; peak of the whole process |

Missed pairs = late + busy + full + missed_feed + no_result, over expected_pairs; the rule needs at
most 1 % in EVERY counted run (free and 60 % load), and the report shows the worst run.
`feed_to_ready_ms` must include late and dropped pairs with their real feed-to-ready time:
`includes_all_pairs` must be `true`, otherwise the percentile conditions are "not measured".
Only paced runs of 3840x2160, one format (default rgba8) and `seconds` >= 60 count; others are listed
as excluded. A malformed file, or a run with `valid` false, is listed and makes the conditions it
touches "not measured". The VRAM ceiling applies to `session_mb`: 1024 MB, 2048 MB for rife engines.

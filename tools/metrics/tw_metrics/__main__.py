"""python -m tw_metrics {score,report,selfcheck,lpips-validate}"""
import argparse
import sys

from .errors import MetricsError


def parser():
    p = argparse.ArgumentParser(prog="python -m tw_metrics")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("score", help="score one run against its reference clip")
    s.add_argument("--reference", required=True, help="reference FFV1 clip, 2N+1 frames")
    s.add_argument("--run", required=True, help="run.json (generated.mkv must sit beside it)")
    s.add_argument("--out", required=True, help="scores.json to write")
    s.add_argument("--manifest", help="manifest: clip -> group, held_out, kind, info")
    s.add_argument("--info", help="tw-synth --info file of the reference (marks hard cuts)")
    s.add_argument("--threads", type=int, default=4, help="LPIPS threads, at most 4")
    s.add_argument("--no-lpips", action="store_true", help="skip LPIPS (fast checks only)")
    s.add_argument("--progress", action="store_true")

    r = sub.add_parser("report", help="JSON and Markdown report from scores and timing files")
    r.add_argument("--runs", nargs="+", required=True, help="scores.json files")
    r.add_argument("--timing", nargs="*", help="tw-bench timing JSON files")
    r.add_argument("--out", required=True, help="output directory")
    r.add_argument("--baseline", default="amf")
    r.add_argument("--manifest", help="manifest: its held_out clips are the held-out set")
    r.add_argument("--format", default="rgba8", help="pixel format of the timing runs that count")
    r.add_argument("--vram-ceiling-mb", type=float,
                   help="session ceiling; default 1024, 2048 for rife engines")
    r.add_argument("--licensed", help="comma list of engines whose license is approved")

    c = sub.add_parser("selfcheck", help="check the instruments on procedural pictures")
    c.add_argument("--out")
    c.add_argument("--threads", type=int, default=4)
    c.add_argument("--no-ffmpeg", action="store_true")

    v = sub.add_parser("lpips-validate", help="tiled LPIPS against the whole picture")
    v.add_argument("--width", type=int, default=1920)
    v.add_argument("--height", type=int, default=1080)
    v.add_argument("--tile", type=int, default=1024)
    v.add_argument("--halos", type=int, nargs="+", default=[0, 32, 64, 128])
    v.add_argument("--raw", help="RGBA8 stream from tw-synth of the same size")
    v.add_argument("--raw-count", type=int, default=3)
    v.add_argument("--threads", type=int, default=4)
    return p


def main(argv=None):
    args = parser().parse_args(argv)
    try:
        if args.cmd == "score":
            from . import score
            from .lpips_tiled import Lpips
            model = None if args.no_lpips else Lpips(threads=args.threads)
            prog = (lambda i, n: print("pair %d/%d" % (i, n), file=sys.stderr)
                    if i % 25 == 0 or i == n else None) if args.progress else None
            score.score_run(args.reference, args.run, args.out, args.manifest, args.info, model,
                            prog)
            return 0
        if args.cmd == "report":
            from . import report
            return report.main(args)
        if args.cmd == "selfcheck":
            from . import selfcheck
            return selfcheck.main(args)
        from . import validate
        return validate.main(args)
    except MetricsError as e:
        print("error: " + str(e), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())

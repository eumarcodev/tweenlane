# Tweenlane

Real-time video frame generation for AMD GPUs on Windows.

Tweenlane takes two consecutive video frames and synthesizes the frame between
them, to raise the frame rate of ordinary video that carries no depth and no
motion vectors.

> **Status: early development.** The test tools exist (a memory watchdog, a synthetic video
> generator and a video reader); there is no frame generator yet. See the [plan](docs/PLAN.md).

## Goals

- A standalone library with its own API.
- First target: 3840x2160 SDR, 30 to 60 fps, at most 33 ms from capture to
  present.
- Second target: 3840x2160 SDR, 60 to 120 fps.
- Components that allow public redistribution.
- Quality measured by withholding real frames, generating them again and
  comparing them with the originals (PSNR, SSIM and LPIPS).

## How this project is run: engineering principles and AI

AI writes much of the code and analysis in this project, but nothing here is improvised. The
problem, the goals, the acceptance criteria and the quality rules are mine, and the AI works inside
them. They are the same rules I apply in my professional work. Most of them are still
commitments; each one will be checkable in the repository as the work lands.

1. **Measure before claiming.** A gain counts only with a real measurement: the same PC, driver,
   videos and settings, with the mean, p95 and p99 (never a single number) and without the warm-up.
   When there is no measurable gain, it is reported as such. Raw results, failed attempts included,
   will go into `docs/evidence/`.
2. **The decision rule comes before the numbers.** The thresholds that make one engine replace
   another are fixed in the [plan](docs/PLAN.md) before the benchmark runs, and a tie keeps the
   simpler engine. Part of the videos is held out and never used for tuning.
3. **Real frames are the judge.** Quality is measured by withholding real frames from a video
   at the output rate (60 or 120 fps), generating them again and comparing them with the originals (PSNR, SSIM and LPIPS). The
   hard cases are reported one by one: fast motion, occlusion, text and HUD, scene cuts and
   transparency. Repeating and blending frames are always in the table as the floor.
4. **The instruments are checked first.** The metrics must score a frame against itself as
   identical and a frame shifted by one position as worse, and every engine must pass a test with
   marked frames that proves which source frames its output lies between.
5. **Every test starts from a known state.** Each run uses a new process, and runs alternate
   between the cases compared, because a cost can only be attributed from alternated pairs. The
   driver version and the SHA-256 of each video are stored with the result.
6. **Memory is guarded in every test.** A separate watchdog reads RAM, committed memory and VRAM
   and stops the test before any of them runs out. It is built and tested before any GPU code.
7. **Independent by construction.** Tweenlane is built from public research and from code with a
   compatible license. No closed SDK is reverse engineered. Other frame generators are run
   and compared with only when their license allows it: the terms are read and recorded first, and
   without that record they stay out. The API has its own names and structure. The license of the
   code and the license of the model weights are checked separately.
8. **Sources, or "not verified".** Every technical or licensing claim cites its source. What could
   not be confirmed is marked as not verified.
9. **Phases with a way out.** Every phase has a measurable condition for being done and another for
   giving up, written in the [plan](docs/PLAN.md). Nothing is called finished while something is
   pending.
10. **Architecture with separate responsibilities and a set budget.** The library generates frames;
    capturing and presenting belong to the host. The first target is 3840x2160 SDR, 30 to 60 fps,
    with at most 33 ms from capture to present, of which generation may take 10 ms (p99). The second
    target, 60 to 120 fps, allows it 8.3 ms (p99), half the interval between real frames. A late
    generated frame is dropped and counted; a real frame is never dropped.
11. **Test the real use case, not only the easy one.** Performance is measured with the GPU free
    and also busy with a game, and the cost to that game is measured too.
12. **Team process, even on a personal project.** From the first line of code: Git Flow (`develop`
    and `main`, one branch per topic, small pull requests), Conventional Commits with DCO, green CI,
    C++20 without warnings, and unit tests for the logic that decides results.
13. **Mistakes in the open.** The AI's mistakes and how they were caught are listed in
    [AI models used, and the mistakes they made](#ai-models-used-and-the-mistakes-they-made), not
    erased from the history.
14. **Cost and continuity.** Every step is checked before waiting on it. What each step taught goes
    into a project memory, [ai-memory](https://github.com/akitaonrails/ai-memory), so any session,
    from any agent, can continue without losing context.

**Who does what.**

| Who | What |
|---|---|
| Me | The problem and the goal, the scope decisions, the acceptance criteria, the process rules, the approval of every plan, download, license and publication, the hardware and the visual checks |
| The AI | The research, the plan, the implementation, the tests, running the measurements and drafting the documentation, always inside these rules and with the result reviewed before it goes into the project |

## Independence

Tweenlane is an independent implementation, based on public research and on
code with a compatible license. It is not affiliated with or endorsed by AMD.
Product names are trademarks of their respective owners.

## AI models used, and the mistakes they made

This project is built with AI, and we want to be clear about how.

**Models**
- **Claude Opus 5.5** (`claude-opus-5-5`), in [Claude Code](https://claude.com/claude-code): the
  main agent, working with the author. It orchestrates the work, reviews it and did the research,
  the plan, this README and the watchdog. Its commits carry the `Co-Authored-By: Claude Opus 5.5`
  trailer. A helper agent read some of the web pages used in the research.
- **Claude Sonnet 5.5** (`claude-sonnet-5-5`): wrote the build skeleton, the synthetic generator
  and the video reader, as agents started by the orchestrator. Its commits carry the
  `Co-Authored-By: Claude Sonnet 5.5` trailer. Every diff is reviewed by the orchestrator before it
  is merged.

**What stays with the author:** every decision, the approval of every plan, download, license and
publication, the visual check of the picture, and the hardware itself.

**No performance or quality number of Tweenlane exists yet.** The figures in this README are
targets, not measurements.

**Mistakes the AI made, and how they were caught:**
- **A passing reading taken as the state of the PC (30 November 2026):** the first version of the
  plan said that no GPU test could start, from one reading of 14.95 GB of VRAM in use and 3.2 GB of
  committed memory free. A second reading, taken at the end of the same session, showed 3.23 GB and
  19.9 GB. The author later said that LM Studio was running during the first reading; that was not measured. The plan now asks for ten minutes of
  stable readings before the first GPU test.
- **A Git command without its directory (30 November 2026):** the AI's first attempt to create the
  repository relied on the shell's current directory, which can act on the wrong repository. A
  safety hook on the author's PC blocked it before anything ran, and it was repeated with the
  directory named in each command.
- **A header that hid another one (30 November 2026):** a shared header named `process.h` hid the C
  runtime header of the same name that `<thread>` needs. The build of three later tasks failed on
  it, and the review of the first task missed it. The header was renamed.
- **A splitter that said "clean end" after a failure (30 November 2026):** the splitter of the video
  reader reported a clean end on the call after a failure, so a truncated video could pass as
  complete. Its tests never called it twice. It was found by reading the code in review, and fixed
  with a test that failed first.
- **A frame count that was one short (30 November 2026):** the plan said that a 10 s clip gives 300
  evaluated frames with 600 source frames. The last pair needs one more frame. It was found while
  reviewing the reader, and the plan was corrected.
- **A completion port closed too early (30 November 2026):** the watchdog closed its completion port
  while the sensor thread could still post to it. Its author's own review found it. No test covers
  it.

## License

[MIT](LICENSE).

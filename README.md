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

## Test videos

The quality of real video is measured on five excerpts of the game recordings from Twitch in the
[Xiph.org test media collection (Derf's)](https://media.xiph.org/video/derf/): 1920x1080, 60 frames per
second, 4:2:0, uncompressed, frames 1200 to 1800 of each (601 frames, 10 seconds). The excerpts were
fixed before anybody looked at them. Thanks to Xiph.org and to Twitch for publishing them.

| Clip | SHA-256 of the excerpt (first 16 digits) |
|---|---|
| [GTAV](https://media.xiph.org/video/derf/twitch/y4m/GTAV.y4m) | `a9d213313c51795a` |
| [WITCHER3](https://media.xiph.org/video/derf/twitch/y4m/WITCHER3.y4m) | `4e0e60c716103ec9` |
| [CSGO](https://media.xiph.org/video/derf/twitch/y4m/CSGO.y4m) | `4b9fd638335006f7` |
| [EuroTruckSimulator2](https://media.xiph.org/video/derf/twitch/y4m/EuroTruckSimulator2.y4m) | `45bfa6fa53378628` |
| [RUST](https://media.xiph.org/video/derf/twitch/y4m/RUST.y4m) | `001fe25a1838439a` |

The [notice of the collection](https://media.xiph.org/video/derf/twitch/copyright.txt) places the recordings
in the public domain, and says that they may contain copyrighted work that can only be used in
compliance with fair use: the games belong to their owners. The names of the games only identify the
clips. No frame of them is in this repository, and none is published. Full hashes and terms are in
[docs/licenses.md](docs/licenses.md). The other test pictures are generated by the code of this project.

## AI models used, and the mistakes they made

This project is built with AI, and we want to be clear about how.

**Models**
- **Claude Opus 5.5** (`claude-opus-5-5`), in [Claude Code](https://claude.com/claude-code): the
  main agent, working with the author. It orchestrates the work, reviews it and did the research,
  the plan, this README and the watchdog. Its commits carry the `Co-Authored-By: Claude Opus 5.5`
  trailer. A helper agent read some of the web pages used in the research.
- **Claude Opus 5.5 and Claude Fable 5.2**, as agents started by the orchestrator: Opus agents wrote
  the FRC engine, its fake component and its tests, and a Fable agent reviewed them, read-only.
  What they got wrong is listed below.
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
- **A test probably reset the GPU of a PC in use (30 November 2026, 11:01):** the biggest one. A new,
  uncommitted warm-up of the AMD FRC engine ran on the card while the author was working. Other
  programs failed and the display processes restarted. No driver event was logged, so the reset is
  strongly indicated, not recorded, and its cause is not proven. The likely one is a texture let go
  with work still queued. The model test written afterwards flags the old code for that, but stops
  before its two queued submits, so it does not prove them guilty. What went wrong before that: code
  about the life of GPU objects went straight to the card; the script stopped on a list of words, not
  on every nonzero exit code, and ran two more cases; the watchdog could not end two process trees;
  and the orchestrator let GPU tests run on a PC that was in use.
- **The order of the work (30 November 2026):** the whole measuring rig was built before the FRC
  component had been tried for an hour. The cost of clearing its history at a cut, about 85 ms, came
  out only when the engine was written.
- **Too much plan for a personal project (30 November 2026):** the rig was planned in more detail than
  the project needed, and took most of the effort and of the quota.
- **Reviews that approved too soon (30 November 2026):** the review of the first task missed the
  `process.h` problem above, and a guard test that depended on the memory of the machine was approved.
- **A busy PC that was not noticed (30 November 2026):** a virtual machine was running, and the
  orchestrator saw it only when the author asked. In between, an agent compiled and tested, waiting for
  memory for minutes and competing with the author's work.
- **A decision report with biases (30 November 2026):** the first version of the report favored a slow
  engine, or one that failed on some clips. The review found it.
- **An LPIPS that was wrong (30 November 2026):** the plain blocks that the plan asked for were off by up
  to 4.86 %. Found while validating.
- **A lock held too long (30 November 2026):** the measurement lock was held for about 12 minutes, against
  the 5 allowed.
- **A series repeated after its numbers were seen (30 November 2026):** the NV12 series was run again. Both
  were published.
- **Probes without the lock (30 November 2026):** some FRC timings were taken without the measurement
  lock, so they are only indicative.
- **A license announced before it was read (30 November 2026):** the license file of the driver was
  described as the contract. It held the licenses of third parties.
- **A wrong progress count (30 November 2026):** the author was told 7 of 12 tasks instead of 8. It was
  corrected in the same message.
- **A copy that cleared the chroma (30 November 2026):** `CopyResource` zeroed the chroma of NV12 on the
  real card. Only the test on the card found it.
- **A pull request text that was wrong (30 November 2026):** that of #12 said that no time of FRC in 4K had
  been seen. A probe had measured the CPU in 4K NV12. It was corrected minutes after the merge.
- **An alignment test that was loosened after failing (30 November 2026):** it accepted an exact copy of B
  with the fallback off, and half a pixel on odd displacements. The criterion of the plan is the
  default again.
- **Control tests on an old binary (30 November 2026):** two of them ran a binary from before a build that
  had failed. They prove nothing.
- **A commit with a failing test (30 November 2026):** the new engine went in with its randomized model
  test failing. The fake component had found a real defect in it (a `REPEAT` that was counted, so a copy
  of A went out as generated), which the next commit fixed.
- **Mutations that proved nothing (30 November 2026):** a batch came out as all caught because the test
  filter ran nothing. It was thrown away. Another mutation did not build, so it had never run.
- **A wrong command (30 November 2026):** `sc`, the Windows service tool, was run by mistake. It only
  printed its help.
- **A handoff saved to a file (30 November 2026):** the orchestrator saved it there instead of in the
  project memory. The author pointed it out.
- **A commit titled "does not build" (30 November 2026):** it built, and the title and the missing full
  test run were both left in the history of the branch.
- **Two defects in the new engine that its author did not see (30 November 2026):** only the fence value of
  the newest input was read, though the component may raise that of an older one; and a texture of the
  component could be let go after it, by the order of the members. The fake did not look for either.
  The orchestrator found both by reading, and they were fixed with tests that failed first.
- **A hole that the tests claimed to cover (30 November 2026):** the mutation that ignores the reference
  that the component keeps to an input survived, because the fake did not model it. It does now.
- **Defects in the alignment test (30 November 2026):** it did not wait for the work of a held pair, and
  one of its deliberately wrong engines waited for the wrong thing. Found while it was rewritten.
- **A judge that was wrong at first (30 November 2026):** the first draft of the picture judge was off by
  one pixel and took a small blend for half way, the first pace test did not notice a missing cut, and
  a hold counted as a tween that took 0 ms. All were found before they ran on the card.
- **Readings of a real PC in a commit (30 November 2026):** the brief asked for a recorded sample of the
  incident and a rule forbade such readings, and the orchestrator did not see the conflict. An agent
  committed the name of a program and exact memory figures. Later another agent committed a Python cache
  file, with a local path in it, by `git add -A`. Neither was pushed: the public branch was rebuilt
  without them.
- **Rules broken by the agents (30 November 2026):** two builds at once, above the limit; a merge before the
  full test run that was required; commits made after only part of the tests, or before their
  mutations had run; and a large heredoc, which was forbidden and failed on quoting. The orchestrator
  repeated that last one while writing this list.
- **A review that was about to be skipped over (30 November 2026):** the orchestrator read the rewritten
  engine, found nothing to stop it, and planned to run it on the card with the author away. An independent
  read-only review said no: there was no minimal case, no sign of life while a component opened, two
  components at once in one case, a runtime library that was unloaded, and a fake kinder than the real
  component. The conditions were implemented first; then the author, told of the "no", allowed the
  runs without being present.
- **Work on the memory of other projects (30 November 2026):** a batch of simulations included projects that
  have nothing to do with this one, without a clear request. The permission system refused it, and the
  author authorized it later. The summary of that work also said that nothing was deleted, which was
  true only of part of it.
- **A wrong number in a message (30 November 2026):** a message to the author said that 23 hardware cases
  had passed. It was 22, and one had failed.
- **Hardware runs that did not start (30 November 2026):** the orchestrator built a case list with a Windows
  line ending stuck to a name, and the first fix did not work. The runner refused both batches before
  anything started. A test was also called without its required argument.
- **A clue that proved nothing (30 November 2026):** the orchestrator told the author that the marker, exactly half
  way at 6 pixels, meant that only the texture was misplaced. The marker moves by 8 pixels whatever the
  scene does, so it is no control. It also gave the estimator a 30 % chance of being at fault, and a test
  with no GPU cleared it. The survey below settled it.
- **A limit of FRC that was measured, not solved (30 November 2026):** displacements of 5, 6 and 7 pixels come out
  with the middle 1 pixel off, in the same direction, in all the textures of a survey of 65 cases, in both
  profiles and in 1080p (hard-edged blocks at 6 pixels are at the 0.5 limit). 1 to 4 and 8 to 14 pixels are exact.
- **Two hardware cases that failed, and are still open (30 November 2026):** with a displacement of 6 pixels,
  to either side, 8 of 8 outputs were 1.00 pixel off the middle, against the 0.5 allowed. Speeds of 2, 3,
  4, 10, 16 and 32 pixels passed. The criterion was not loosened.
- **A pace test that could not see what it was for (30 November 2026):** it gave the pictures ready before
  the call. In 8 of 12 small gated cases the first pair after a cut took about 13 ms in `tw_feed`, above the
  10 ms allowed. Nothing in those tests checked the time, so they passed. Found by reading the output.
- **A conclusion drawn too early (30 November 2026):** the orchestrator told the author, and wrote in a pull
  request, that FRC waits on the CPU for a picture that is not ready, and the author approved a fix for
  that. A trace of one case then showed that of five such pairs only the first was slow (13.2 ms; the others
  took 1.0 to 1.3 ms). So it looks like a cost of the first pending picture, once, not a wait.
  The text was corrected and the fix was not made on that ground.

## License

[MIT](LICENSE).

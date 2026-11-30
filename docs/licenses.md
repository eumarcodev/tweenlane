# License records

The license gate of the [plan](PLAN.md) (section 4): what was read, when, and what Tweenlane may do
because of it. A component without a record here is not run, read or compared with. This is a
reading by the project, not legal advice.

## AMD AMF: headers and samples

- **Read:** `LICENSE.txt` of [GPUOpen-LibrariesAndSDKs/AMF](https://github.com/GPUOpen-LibrariesAndSDKs/AMF),
  release v1.5.3, on 30 November 2026.
- **Terms:** MIT, plus a notice that no rights over codec standards are granted.
- **Allowed here:** include the headers, with the notice in `THIRD_PARTY_NOTICES.md`.

## AMD AMF: runtime in the driver (FRC)

- **Read:** [AMD Software End User License Agreement](https://www.amd.com/en/legal/eula/amd-software-eula.html)
  and its Supplemental Terms for Adrenalin Edition, in full, on 30 November 2026. The page shows no
  version and no date. That it governs the AMF runtime is inferred: the runtime is installed by the
  driver package. An older agreement (2022) is also installed by the driver; only parts of it were
  read.

| Topic | What the text says |
|---|---|
| Use | install, copy and reproduce in object code, with systems that include AMD processors (section 2) |
| Reverse engineering | not allowed, except as the law allows (3) |
| Distribution | not allowed (3) |
| Free software licenses | not allowed to use, modify or distribute it so that any part becomes subject to one (3) |
| Benchmarks and publishing results | not stated |
| Comparing, competing products | not stated |
| Calling the runtime from an application | not stated; the MIT headers are published for that purpose |
| AI features | subject to AMD's Responsible AI Use Policy (Supplemental Terms, 1); whether FRC counts as one is not stated, and that policy was not read |
| Changes | AMD may change or retire features without notice (11) |

- **Allowed here:** load the runtime already installed with the driver, through the MIT headers,
  measure it and publish the results.
- **Not done here:** ship the runtime or any part of the driver, inspect or modify its code, or use
  its output to train or tune another engine.
- **Open question:** a host under the GPL that uses the FRC engine. The restriction on free software
  licenses must be analyzed before any such integration.

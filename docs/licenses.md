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

## Quality metrics: LPIPS, PyTorch, torchvision and the AlexNet weights

- **Read:** the package metadata (pip) of the versions installed for the metrics tool, on
  30 November 2026, and the README of torchvision about pretrained models.
- **LPIPS code** (`lpips` 0.1.4): BSD-2-Clause. Its small linear-layer weights ship inside the package.
- **PyTorch** 2.15.0 (CPU build): metadata lists Apache-2.0, BSD-2-Clause, BSD-3-Clause, BSL-1.0,
  ISC, MIT and Zlib components. **torchvision** 0.29.2: BSD (its metadata says "BSD").
  numpy 2.5.4: BSD-3-Clause and others; scipy 1.18.1: BSD; pillow 13.0.0: MIT-CMU. None is
  copied into this repository; they are installed by the user and pinned in
  `tools/metrics/requirements.txt`.
- **AlexNet weights** (`alexnet-owt-7be5be79.pth`, torchvision ImageNet model, which LPIPS loads as its
  backbone): source `https://download.pytorch.org/models/alexnet-owt-7be5be79.pth`, SHA-256
  `7be5be791159472b1fbf3c69796f7cb30dca7ad8466c2df70058c37116cdee02`. **No specific license was
  found** for these weights, and torchvision's README says pretrained models may carry terms from
  the data they were trained on.
- **Allowed here:** use the weights only for local measurement, as a fixed instrument.
- **Not done here:** distribute the weights (the metrics tool never downloads them: a missing file is
  an error), or use them, or any score derived from them, to train or tune an engine.

## Test videos: game recordings of the Xiph.org collection

- **Read:** `copyright.txt` of https://media.xiph.org/video/derf/twitch/ on 30 November 2026, in full. It
  places the recordings in the public domain, and says that they may contain copyrighted work that can
  only be used in compliance with fair use. The games are the work of their owners.
- **What was taken:** by HTTP range, frames 1200 to 1800 of each y4m file, with its header in front.

| Clip | SHA-256 of the excerpt file |
|---|---|
| GTAV | `a9d213313c51795a0ac3b7b7f57c7eb5631be8b85eb868de3079b5f3e12db46f` |
| WITCHER3 | `4e0e60c716103ec98312f6473484af08eed31c01bcc4f044888c58dca65246ba` |
| CSGO | `4b9fd638335006f734c23fd714b77afec4fd1c7916e75274de6dfc641d7e735b` |
| EuroTruckSimulator2 | `45bfa6fa5337862897d43dc3ba94009c06681c91015897eaefb7007ba4e84f48` |
| RUST | `001fe25a1838439a3f3d46117b1bf878715f2caac1133b46e477b416bf5824b3` |

- **Allowed here:** local measurement.
- **Not done here:** put any frame in the repository, publish one, or train on them.

## RIFE: code and weights

- **Read:** the LICENSE files of hzwer/Practical-RIFE, hzwer/ECCV2022-RIFE and nihui/rife-ncnn-vulkan (all
  MIT), and the README of Practical-RIFE, which puts the content of its model links under the same MIT
  license, on 30 November 2026.
- **What was taken:** `RIFEv4.25_0919.zip` from the link in that README, SHA-256
  `e63d481b7ae5d4a4e6ad7ac5b410ff78f3bf7be3b51b2e38ca8152747abde5b4`.
- **Not verified:** the rights of the data it was trained on.
- **Allowed here:** offline comparison, on the CPU, as a reference of quality.
- **Not done here:** put the code or the weights in the repository, distribute them, or train with them.

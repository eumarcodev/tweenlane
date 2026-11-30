# Tweenlane

Real-time video frame generation for AMD GPUs on Windows.

Tweenlane takes two consecutive video frames and synthesizes the frame between
them, to raise the frame rate of ordinary video that carries no depth and no
motion vectors.

> **Status: planning.** There is no code yet.

## Goals

- A standalone library with its own API.
- First target: 3840x2160 SDR, 30 to 60 fps, at most 33 ms from capture to
  present.
- Components that allow public redistribution.
- Quality measured by withholding real frames, generating them again and
  comparing them with the originals (PSNR, SSIM and LPIPS).

## Independence

Tweenlane is an independent implementation, based on public research and on
code with a compatible license. It is not affiliated with or endorsed by AMD.
Product names are trademarks of their respective owners.

## License

Not chosen yet.

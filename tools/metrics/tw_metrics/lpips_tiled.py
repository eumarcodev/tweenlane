"""LPIPS (AlexNet, v0.1) on 8-bit RGB frames, whole or in tiles, CPU only, offline.

The inputs are mapped to [-1, 1] (x / 127.5 - 1). The weights of the AlexNet trunk must already be
in $TORCH_HOME/hub/checkpoints and match the SHA-256 recorded in docs/licenses.md: a missing file
is an error, nothing is downloaded. The tool never trains or tunes anything.

Tiled scheme. AlexNet down-samples by 4, 8, 16, 16, 16 in its five LPIPS layers. LPIPS is the sum
over layers of the mean of a per-position map, so a picture can be cut into tiles whose origin is a
multiple of 16 px: the layer maps of a tile line up exactly with the maps of the whole picture.
Every tile is run with `halo` extra pixels of context on each side, only its own core region of
every layer map is added up, and the sum of each layer is divided by the layer's size for the whole
picture. With halo = 0 this is plain blocks; the context shrinks the error that comes from the
zero padding at the block edges (see validate.py for the measured error).
"""
import hashlib
import os
import warnings

from .errors import MetricsError

WEIGHTS_FILE = "alexnet-owt-7be5be79.pth"
WEIGHTS_SHA256 = "7be5be791159472b1fbf3c69796f7cb30dca7ad8466c2df70058c37116cdee02"
STRIDES = (4, 8, 16, 16, 16)
ALIGN = 16
DEFAULT_TILE = 1024
DEFAULT_HALO = 64  # chosen from the measurement in the pull request, see validate.py


def layer_size(n):
    """Size of the five layer maps along one axis of n pixels: (relu1 ... relu5)."""
    l1 = (n + 4 - 11) // 4 + 1
    l2 = (l1 - 3) // 2 + 1
    l3 = (l2 - 3) // 2 + 1
    return (l1, l2, l3, l3, l3)


def check_weights():
    """Fails unless the AlexNet weights are present offline and are the recorded file."""
    home = os.environ.get("TORCH_HOME")
    if not home:
        raise MetricsError("TORCH_HOME is not set: the AlexNet weights are never downloaded")
    path = os.path.join(home, "hub", "checkpoints", WEIGHTS_FILE)
    if not os.path.isfile(path):
        raise MetricsError("missing weights " + WEIGHTS_FILE + " in TORCH_HOME/hub/checkpoints")
    sha = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            sha.update(chunk)
    if sha.hexdigest() != WEIGHTS_SHA256:
        raise MetricsError("the AlexNet weights do not match the SHA-256 in docs/licenses.md")


class Lpips:
    def __init__(self, threads=4, tile=DEFAULT_TILE, halo=DEFAULT_HALO):
        check_weights()
        if tile % ALIGN or tile <= 0 or halo < 0:
            raise ValueError("tile must be a positive multiple of 16 and halo >= 0")
        import torch
        import torch.hub
        import lpips

        def refuse(*_args, **_kwargs):
            raise MetricsError("a download was attempted: the weights must be local")

        torch.hub.download_url_to_file = refuse
        torch.set_num_threads(max(1, min(4, int(threads))))
        self.torch = torch
        self.tile = tile
        self.halo = -(-halo // ALIGN) * ALIGN  # up to a multiple of 16
        with warnings.catch_warnings():
            # torchvision warns that lpips still passes the old `pretrained` argument.
            warnings.filterwarnings("ignore", category=UserWarning, module="torchvision")
            self.model = lpips.LPIPS(net="alex", version="0.1", verbose=False).eval()
        for p in self.model.parameters():
            p.requires_grad_(False)

    def _maps(self, a, b):
        """Five per-position maps (1, 1, h, w) for two uint8 tiles (h, w, 3)."""
        torch = self.torch
        m = self.model
        x = torch.stack([torch.from_numpy(a), torch.from_numpy(b)]).permute(0, 3, 1, 2)
        x = x.float() / 127.5 - 1.0
        with torch.no_grad():
            f = m.net.forward(m.scaling_layer(x))
            out = []
            for k in range(5):
                n = f[k] / (f[k].pow(2).sum(dim=1, keepdim=True).sqrt() + 1e-10)
                d = (n[0:1] - n[1:2]) ** 2
                out.append(m.lins[k](d))
        return out

    def whole(self, a, b):
        """LPIPS of the whole picture in one pass (the reference definition)."""
        return float(sum(float(m.mean()) for m in self._maps(a, b)))

    def tiled(self, a, b):
        """LPIPS by tiles with context (module docstring)."""
        h, w = a.shape[:2]
        sizes_h, sizes_w = layer_size(h), layer_size(w)
        sums = [0.0] * 5
        for y0 in range(0, h, self.tile):
            y1 = min(y0 + self.tile, h)
            iy0 = max(0, y0 - self.halo)
            iy1 = min(h, y1 + self.halo)
            for x0 in range(0, w, self.tile):
                x1 = min(x0 + self.tile, w)
                ix0 = max(0, x0 - self.halo)
                ix1 = min(w, x1 + self.halo)
                maps = self._maps(a[iy0:iy1, ix0:ix1], b[iy0:iy1, ix0:ix1])
                for k, s in enumerate(STRIDES):
                    r0, c0 = (y0 - iy0) // s, (x0 - ix0) // s
                    r1 = sizes_h[k] - iy0 // s if y1 == h else (y1 - iy0) // s
                    c1 = sizes_w[k] - ix0 // s if x1 == w else (x1 - ix0) // s
                    sums[k] += float(maps[k][..., r0:r1, c0:c1].sum())
        return sum(sums[k] / (sizes_h[k] * sizes_w[k]) for k in range(5))

    def distance(self, a, b):
        """LPIPS used for scoring: whole picture up to one tile, tiles above."""
        h, w = a.shape[:2]
        if h <= self.tile and w <= self.tile:
            return self.whole(a, b)
        return self.tiled(a, b)

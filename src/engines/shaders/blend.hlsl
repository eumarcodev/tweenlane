// out = (a + b + 1) >> 1 on every 8-bit component, with integers only.
//
// The same shader runs for every view the engine binds: R8G8B8A8_UINT (RGBA8), and for NV12
// R8_UINT (luma plane) and R8G8_UINT (chroma plane). A view with fewer than four components just
// leaves the others unused: they are not written.

Texture2D<uint4> a : register(t0);
Texture2D<uint4> b : register(t1);
RWTexture2D<uint4> result : register(u0);

cbuffer Size : register(b0) {
  uint width;   // of the plane being written, in texels
  uint height;
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  // The last group of a row or column is only partly inside the plane.
  if (id.x >= width || id.y >= height) return;
  result[id.xy] = (a[id.xy] + b[id.xy] + 1u) >> 1u;
}

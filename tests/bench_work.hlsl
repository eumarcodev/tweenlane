// Work of a known shape: each thread runs a chain of integer steps, each one needing the result of
// the one before, so the time grows in proportion to `steps`. The result is written, so nothing can
// be left out.

RWTexture2D<uint4> result : register(u0);

cbuffer Work : register(b0) {
  uint steps;
};

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint state = id.x * 0x9E3779B9u + id.y;
  for (uint i = 0; i < steps; ++i) {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
  }
  result[id.xy] = uint4(state, state >> 8, state >> 16, 255) & 255u;
}

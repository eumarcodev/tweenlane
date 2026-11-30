#ifndef TWEENLANE_CORE_COPY_H
#define TWEENLANE_CORE_COPY_H

#include <d3d12.h>

namespace tw {

// Records the copy of every plane, one by one. Not CopyResource: on the reference GPU, on a compute
// queue, it left the chroma plane of NV12 behind (found by the content test on the hardware).
inline void record_copy(ID3D12GraphicsCommandList* list, ID3D12Resource* destination,
                        ID3D12Resource* source) {
  const UINT planes = source->GetDesc().Format == DXGI_FORMAT_NV12 ? 2 : 1;
  for (UINT plane = 0; plane < planes; ++plane) {
    D3D12_TEXTURE_COPY_LOCATION to = {};
    to.pResource = destination;
    to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    to.SubresourceIndex = plane;
    D3D12_TEXTURE_COPY_LOCATION from = to;
    from.pResource = source;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  }
}

}  // namespace tw

#endif  // TWEENLANE_CORE_COPY_H

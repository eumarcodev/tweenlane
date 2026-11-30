# AMD AMF headers

Public headers of [GPUOpen-LibrariesAndSDKs/AMF](https://github.com/GPUOpen-LibrariesAndSDKs/AMF),
tag `v1.5.3`, commit `57ee0cfb0e1a08d9041f77435653794c1b012be0`, byte for byte. Only those that
`src/engines/amf.cpp` includes, directly or not: `components/FRC.h`, `core/Factory.h`,
`core/D3D12AMF.h` and what they include. MIT, see `LICENSE.txt`. No library and no runtime is here:
the runtime comes with the driver of the user.

To update: take the same files from the new tag with `git show <tag>:amf/public/include/...` (no end
of line conversion: `.gitattributes` keeps the bytes), follow their `#include` lines, replace
`LICENSE.txt`, change this file and `THIRD_PARTY_NOTICES.md`, and record the license again in
`docs/licenses.md`. Then run every case of `amf_alignment_test` again.

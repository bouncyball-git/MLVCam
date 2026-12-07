# liblj92 (decoder for checking)

Andrew Baldwin's lossless JPEG library (MIT), as MLV-App ships it (`src/mlv/liblj92/`), with
MLVRaw Lab's fixes and fast paths (`lj92_changes.md`; copied from MLVRaw Lab's
`third_party/mlvapp/liblj92/` on 7 December 2026, unchanged). MLVCam decodes its LJ92 frames with
it in the tests and tools, the original paths (`lj92_fast = 0`, MLV-App's) and the fast ones, to
check that what it writes reads where it will be read. The recorder's own encoder is
`core/lj92/`.

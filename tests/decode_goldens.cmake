# RTM Testing_05, Encode_12
# DecodeGoldens_30: the decode goldens the tests read on every cell, pinned by size and SHA-256.
# Hosted with the Iris File Extension's conformance fixtures, under decode-goldens/. A regenerated set
# replaces the hosted files and its pins change here in the same commit (decided 2026-11-28, while
# the format is still in development and no released build reads them). Fetched into the build folder
# by scripts/fetch_decode_goldens.cmake, the `decode_goldens_fetch` test.
#
# The set: an 8 x 8-tile (2048-pixel) window of tissue from a lossless HTJ2K whole-slide image,
# copied frame for frame, and a five-plane Z-stack made from the same window, each plane moved and
# blurred by its own amount so that no two planes are alike (a stack blurred alike either side of
# focus has mirror-identical planes and cannot show a reversed Z order). Each source is encoded as
# JPEG and as AV1 (the stack as AV1 alone) at layer steps 2 (four layers) and 4 (three layers), the
# encoder's defaults otherwise: quality 90, JPEG 4:2:2, AV1 4:2:0, effort 0.
# Regenerated 2026-11-28 for the Iris File Extension's 1.1 file header of 46 bytes (SUMMARY_OFFSET):
# each .iris file is 8 bytes longer and decodes to the same pixels; the sources are unchanged.
set(DECODE_GOLDENS_URL "https://examples.iris.aptix.bio/decode-goldens")

# <path under the prefix>|<bytes>|<SHA-256>
set(DECODE_GOLDENS
    "src/grid_8x8/grid_8x8.dcm|8789764|a781e1350af2e985b3f8113ae0630e11d7a417ceca2948e5eba1f1e912b4207e"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|30923512|94f7ccd54a75f50d4a79ade944cb998be77c0ba8fa21cee67cb112610ccf8f97"
    "iris/grid_8x8.jpeg.iris|2089033|4838d1ebb0aac9cca3384a8fbdca15996b5d7cd794591ee95750e756f587fba8"
    "iris/grid_8x8.av1.iris|2197093|bebdbbaf981aba5b3c2443ce681cbb9047b08d896c3e79a4bd19c913c1e4e8ae"
    "iris/grid_8x8_z5.av1.iris|4578478|fc8bf219d325a715c97a837af674662bc21e8aea92a3ec7effe8212f5c8638d2"
    "iris/step4/grid_8x8.jpeg.iris|1613091|a8d46ec1244bfa0fa3f3c4ea7a9b48ef95f40c997c9712e0ccaafeedef6b1287"
    "iris/step4/grid_8x8.av1.iris|1700183|5568df606762935ae932a9cd13a247a631a7ec917456be31395368b41e792b09"
    "iris/step4/grid_8x8_z5.av1.iris|3518551|2577641cae65ef042cb3a23f7745797f94f577b7e296a461678fdc3fbc8eef89"
)

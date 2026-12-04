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
# Regenerated 2026-11-28 for the Iris File Extension's 1.1 file header of 46 bytes (SUMMARY_OFFSET),
# and 2026-11-29 for its 1.1 TILE_TABLE of 46 bytes without MIP_LEVELS and for the slide's extent at
# its highest-resolution layer (Encode_17): each .iris file is 2 bytes shorter than the set before,
# records the source's 2048 x 2048 pixels, and decodes to the same pixels; the sources are unchanged.
# Extended 2026-12-03 (CipherGoldens_32.17): the single plane's exact pixels, src/grid_8x8.rgb (64 tiles
# of 256 x 256 RGB in the encoder's tile order), so a viewer's test scores a drawn golden against its
# source; and the two cipher goldens, cipher/grid_8x8.<encoding>.cpu.iris, the single plane encoded with
# its slide model trained on the CPU (the same bytes on every platform, D40), its codebook and index
# streams, the scanner's I2S 0.1 pairs and a synthetic patient's FHIR clinical stream, every value of
# both test data (tools/decode_goldens/cipher_goldens.py). Their scores are pinned in
# decode_goldens_pins.cmake (DECODE_GOLDEN_CIPHER_SCORES). The earlier files are unchanged.
# The two cipher goldens regenerated 2026-12-03 for the Iris File Extension's flattened CIPHER, the
# entries' array with no header block before it: each is 18 bytes shorter and scores as before.
# Made again 2026-12-03 with the I2S pairs sorted by key (D40, amended), so the encode is the same
# bytes on every standard library: the same sizes and scores, the pairs' order alone changed.
set(DECODE_GOLDENS_URL "https://examples.iris.aptix.bio/decode-goldens")

# <path under the prefix>|<bytes>|<SHA-256>
set(DECODE_GOLDENS
    "src/grid_8x8/grid_8x8.dcm|8789764|a781e1350af2e985b3f8113ae0630e11d7a417ceca2948e5eba1f1e912b4207e"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|30923512|94f7ccd54a75f50d4a79ade944cb998be77c0ba8fa21cee67cb112610ccf8f97"
    "src/grid_8x8.rgb|12582912|dc2a056b0d8b15941cb8b1bd58f3ec699556f81dcc8f21797ec6646952392aa5"
    "iris/grid_8x8.jpeg.iris|2089031|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "iris/grid_8x8.av1.iris|2197091|feaf5e4dc0c2e633bb7e755f9a7f5f2dd0f3292492e6a79865630c7d26a6afcf"
    "iris/grid_8x8_z5.av1.iris|4578476|4c4401512230c8b1d92f941d54d8496ca0bde2fd47cc349fa6882b6feb344a8f"
    "iris/step4/grid_8x8.jpeg.iris|1613089|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    "iris/step4/grid_8x8.av1.iris|1700181|91d2d06f368e1e1ead84be3f1ca971773e5ee494e37ef838abc19b4a831d55d6"
    "iris/step4/grid_8x8_z5.av1.iris|3518549|9d46d7ea83ec873f83d554d9a42c37f8f8b1e72276163126ec797cde9d22f363"
    "cipher/grid_8x8.jpeg.cpu.iris|2133267|f7e1db242cc35b3fae73d97cb91117085bc1494864f878781e18a287c36e6116"
    "cipher/grid_8x8.av1.cpu.iris|2235145|c3b5cc1f6f587617ddedb177ac9ab0d730452e991f13d89532169102b16b8b75"
)

# Copyright (c) 2026 Aptix Bio
#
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
# Regenerated 2026-12-07 (SummaryAdopted_20.8) for the Iris File Extension's file summary, which its
# Builder now writes after the header of every slide (Aptix-Bio/Iris-File-Extension#23): each .iris
# file and each cipher golden is 106 bytes longer and decodes to the same pixels, the cipher goldens
# score as before, and a second encode gives the same bytes; the sources are unchanged.
# Made again 2026-12-12 (Av1AllIntra_47.3) for the one-plane AV1 tiles' all-intra encode: the three one-plane AV1
# goldens change (tests/decode_goldens_log.md), the rest are the same bytes. The set is hosted whole under a dated
# prefix, decode-goldens/2026-12-12/, with its decoded.json, so the earlier set stays where earlier commits fetch it.
# Made again 2026-12-14 for the model and codebook of 2026-12-13 (TissueWeighted_47.7: each value weighed by its tissue
# weight, lambda 10, 576 samples, none held out): the two cipher goldens change (tests/decode_goldens_log.md), the rest
# are the 2026-12-12 set's bytes, hosted whole under decode-goldens/2026-12-14/ with its decoded.json.
# Made again 2026-12-27 (ChromaRounded_50) for an AV1 tile's U and V rounded to the nearest level: the four AV1 goldens and
# the AV1 cipher golden change (tests/decode_goldens_log.md), the rest are the 2026-12-14 set's bytes, hosted whole under
# decode-goldens/2026-12-27/ with its decoded.json.
set(DECODE_GOLDENS_URL "https://examples.iris.aptix.bio/decode-goldens/2026-12-27")

# <path under the prefix>|<bytes>|<SHA-256>
set(DECODE_GOLDENS
    "src/grid_8x8/grid_8x8.dcm|8789764|a781e1350af2e985b3f8113ae0630e11d7a417ceca2948e5eba1f1e912b4207e"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|30923512|94f7ccd54a75f50d4a79ade944cb998be77c0ba8fa21cee67cb112610ccf8f97"
    "src/grid_8x8.rgb|12582912|dc2a056b0d8b15941cb8b1bd58f3ec699556f81dcc8f21797ec6646952392aa5"
    "iris/grid_8x8.jpeg.iris|2089137|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "iris/grid_8x8.av1.iris|2335024|53c12d51361b69d4f949e077192e07e2aaa9604f4f8e6bb3e02708991a37e48a"
    "iris/grid_8x8_z5.av1.iris|4580003|178fb3296ac47f2cccc07f9f6dd45d999c39b38f91befebda5f32a0cf7441964"
    "iris/step4/grid_8x8.jpeg.iris|1613195|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    "iris/step4/grid_8x8.av1.iris|1815736|8531ff00f9aecdf73a3c8fc1a2fa43738c9305704de1ea042bdce815b234b2dd"
    "iris/step4/grid_8x8_z5.av1.iris|3518844|4c880e4ff51d5127842ffb3d44edb18dd31e939860ade8e3b3c4fca3b9e02feb"
    "cipher/grid_8x8.jpeg.cpu.iris|2137405|f1b42e58ed8b93da4562e92689ca5f447c6ffd52ea754328dc8e651afd2ad9a1"
    "cipher/grid_8x8.av1.cpu.iris|2373919|d4ca3f6f67505e371fcc39ad70c1203a92acce7a3971b48949c19de0e28f7feb"
)

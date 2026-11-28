# RTM Testing_05, Encode_12
# DecodeGoldens_30: the decode goldens the tests read on every cell, pinned by size and SHA-256.
# Hosted with the Iris File Extension's conformance fixtures, under a versioned prefix that is never
# overwritten: a changed golden takes a new prefix and new pins here. Fetched into the build folder
# by scripts/fetch_decode_goldens.cmake, the `decode_goldens_fetch` test.
#
# The set: an 8 x 8-tile (2048-pixel) window of tissue from a lossless HTJ2K whole-slide image,
# copied frame for frame, and a five-plane Z-stack made from the same window, each plane moved and
# blurred by its own amount so that no two planes are alike (a stack blurred alike either side of
# focus has mirror-identical planes and cannot show a reversed Z order). Each source is encoded as
# JPEG and as AV1 (the stack as AV1 alone) at layer steps 2 (four layers) and 4 (three layers), the
# encoder's defaults otherwise: quality 90, JPEG 4:2:2, AV1 4:2:0, effort 0.
set(DECODE_GOLDENS_URL "https://examples.iris.aptix.bio/decode-goldens/v1")

# <path under the prefix>|<bytes>|<SHA-256>
set(DECODE_GOLDENS
    "src/grid_8x8/grid_8x8.dcm|8789764|a781e1350af2e985b3f8113ae0630e11d7a417ceca2948e5eba1f1e912b4207e"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|30923512|94f7ccd54a75f50d4a79ade944cb998be77c0ba8fa21cee67cb112610ccf8f97"
    "iris/grid_8x8.jpeg.iris|2089025|816cedfa269fd0c79a37741bc610c7c52d444aed0639d6c8371ec28b70e84edc"
    "iris/grid_8x8.av1.iris|2197085|ee9079e386ef0c5cb8e0ad6329138ab0aa2152e136c5fb8b36614141ebeaa468"
    "iris/grid_8x8_z5.av1.iris|4578470|7d7ad24f568bc28c89f33abdc9f978475640d4605c81e688550caa69faa2ad2c"
    "iris/step4/grid_8x8.jpeg.iris|1613083|efacd38c22203ca70e2a5b54fb3b49e44fe282026f1d366663a5d645b73baa9a"
    "iris/step4/grid_8x8.av1.iris|1700175|981894f0f0ff00a8bffca7016e104b5de5f141163561c40527bcc21343ae2616"
    "iris/step4/grid_8x8_z5.av1.iris|3518543|b1f24ab5c8b0769640c4fb0d7320a01328ffcd5d060bc648495456e6c8021254"
)

# What this build's encoder writes from the golden sources, per build and CPU path (ARCHITECTURE
# D24): <system>-<processor>-<compiler>|<path of the golden it is compared with>|<SHA-256>. The
# goldens themselves are the macOS arm64 encode. A cell with no row here fails, naming the hashes
# its encode gave, so its pins are recorded from a run before they are trusted
# (Av1CrossArchitecture_27.6).
set(DECODE_GOLDEN_ENCODES
    "Darwin-arm64-AppleClang|iris/grid_8x8.jpeg.iris|816cedfa269fd0c79a37741bc610c7c52d444aed0639d6c8371ec28b70e84edc"
    "Darwin-arm64-AppleClang|iris/grid_8x8.av1.iris|ee9079e386ef0c5cb8e0ad6329138ab0aa2152e136c5fb8b36614141ebeaa468"
    "Darwin-arm64-AppleClang|iris/grid_8x8_z5.av1.iris|7d7ad24f568bc28c89f33abdc9f978475640d4605c81e688550caa69faa2ad2c"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.jpeg.iris|efacd38c22203ca70e2a5b54fb3b49e44fe282026f1d366663a5d645b73baa9a"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.av1.iris|981894f0f0ff00a8bffca7016e104b5de5f141163561c40527bcc21343ae2616"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8_z5.av1.iris|b1f24ab5c8b0769640c4fb0d7320a01328ffcd5d060bc648495456e6c8021254"
)

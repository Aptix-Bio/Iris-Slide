# Copyright (c) 2026 Aptix Bio
#
# RTM Testing_05, Encode_12
# DecodeGoldens_30: what the decode goldens (decode_goldens.cmake) decode to and what this
# build's encoder writes from their sources. Kept apart from the download pins, since CI keys its
# cache of the goldens on that file alone and a new cell's pins here must not refetch them.

# What this build's encoder writes from the golden sources, per build and CPU path (ARCHITECTURE
# D24): <system>-<processor>-<compiler>|<path of the golden it is compared with>|<SHA-256>. The
# goldens themselves are the macOS arm64 encode. A cell with no row here fails, naming the hashes
# its encode gave, so its pins are recorded from a run before they are trusted
# (Av1CrossArchitecture_27.6).
set(DECODE_GOLDEN_ENCODES
    "Darwin-arm64-AppleClang|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Darwin-arm64-AppleClang|iris/grid_8x8.av1.iris|53c12d51361b69d4f949e077192e07e2aaa9604f4f8e6bb3e02708991a37e48a"
    "Darwin-arm64-AppleClang|iris/grid_8x8_z5.av1.iris|178fb3296ac47f2cccc07f9f6dd45d999c39b38f91befebda5f32a0cf7441964"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.av1.iris|8531ff00f9aecdf73a3c8fc1a2fa43738c9305704de1ea042bdce815b234b2dd"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8_z5.av1.iris|4c880e4ff51d5127842ffb3d44edb18dd31e939860ade8e3b3c4fca3b9e02feb"
    # Pinned from pull request 11's first CI run (2026-11-28), moved with the sets regenerated 2026-11-29
    # and 2026-12-07: the JPEG files byte for byte macOS arm64's, as pull request 21's three Linux cells
    # gave them at b8df69f.
    "Linux-x86_64-GNU|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Linux-x86_64-GNU|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    "Linux-x86_64-Clang|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Linux-x86_64-Clang|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    "Linux-aarch64-Clang|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Linux-aarch64-Clang|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    # Pinned from the run at c1b004c (2026-11-28), moved with the set regenerated 2026-11-29: the JPEG
    # files byte for byte macOS arm64's. Moved with the set regenerated 2026-12-07 to macOS arm64's
    # hashes by inference from that agreement, until the Windows cells' next run confirms them.
    "Windows-AMD64-MSVC|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    "Windows-AMD64-Clang|iris/grid_8x8.jpeg.iris|5a989c380ceebc2511e87c99186b5325bceab5a7ad248a94b1b89c02bd9416d2"
    "Windows-AMD64-Clang|iris/step4/grid_8x8.jpeg.iris|0ee15c4ed827fc5ff9ee81128432ff2f9ad2c60b0e697d2d2bc321c943f3ad7b"
    # The Windows cells' AV1 encodes, recorded from a Windows 11 x64 run (Ryzen 7 5800X) at a9aadc0,
    # 2026-12-06; MSVC's and clang-cl's agree byte for byte, the single-plane files with macOS arm64's.
    # The single-plane rows moved with the set regenerated 2026-12-07 to macOS arm64's hashes by
    # inference from that agreement, until the Windows cells' next run confirms them. The Z-stacks'
    # differ from macOS arm64's, and their rows return from that run, which until then fails naming
    # the hashes.
    "Windows-AMD64-MSVC|iris/grid_8x8.av1.iris|53c12d51361b69d4f949e077192e07e2aaa9604f4f8e6bb3e02708991a37e48a"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8.av1.iris|8531ff00f9aecdf73a3c8fc1a2fa43738c9305704de1ea042bdce815b234b2dd"
    "Windows-AMD64-Clang|iris/grid_8x8.av1.iris|53c12d51361b69d4f949e077192e07e2aaa9604f4f8e6bb3e02708991a37e48a"
    "Windows-AMD64-Clang|iris/step4/grid_8x8.av1.iris|8531ff00f9aecdf73a3c8fc1a2fa43738c9305704de1ea042bdce815b234b2dd"
    # Every AV1 row moved with the set made again 2026-12-27 (ChromaRounded_50): macOS arm64's from its own encode,
    # Windows clang-cl's from its own (Windows 11 x64), MSVC's by inference from their agreement until its next run.
    # The Z-stacks', recorded from that run's successor, 2026-12-14 at e21ba78 (Windows 11 x64, Ryzen 7 5800X): MSVC's
    # and clang-cl's the same bytes, and the single-plane rows above confirmed by both.
    "Windows-AMD64-MSVC|iris/grid_8x8_z5.av1.iris|7fc049e775447af1e5794a9b9583c6180a904203cd93d6c26662d43c301dd885"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8_z5.av1.iris|e571b07eb77e7bf6d78920bdb0bad491bb7a94fea19efeb4caa517d4fd25f4b4"
    "Windows-AMD64-Clang|iris/grid_8x8_z5.av1.iris|7fc049e775447af1e5794a9b9583c6180a904203cd93d6c26662d43c301dd885"
    "Windows-AMD64-Clang|iris/step4/grid_8x8_z5.av1.iris|e571b07eb77e7bf6d78920bdb0bad491bb7a94fea19efeb4caa517d4fd25f4b4"
)

# This build's AV1 tile streams of the sampled full-resolution source tiles (tiles 0, 27, 36 and 63),
# encoded at the goldens' quality 90 and effort 0, concatenated and hashed: <platform>|<golden>|<SHA-256>.
# On macOS arm64, which made the goldens, each equals the hash of the golden's own stored streams. Moved 2026-12-27
# (ChromaRounded_50): macOS arm64's and Windows clang-cl's rows from their own encodes; the Linux cells' and MSVC's by
# inference from the agreements noted below, until their next run confirms them.
set(DECODE_GOLDEN_TILE_ENCODES
    "Darwin-arm64-AppleClang|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Darwin-arm64-AppleClang|iris/grid_8x8_z5.av1.iris|60be7028f44603bc3a995b1df741f009be21440176d1a1f54bba6e0fb3568b5d"
    # Pinned from pull request 11's first CI run (2026-11-28): x86_64 and arm64 write the sampled tiles'
    # streams byte for byte as macOS arm64 does (Av1CrossArchitecture_27.6).
    "Linux-x86_64-GNU|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Linux-x86_64-GNU|iris/grid_8x8_z5.av1.iris|60be7028f44603bc3a995b1df741f009be21440176d1a1f54bba6e0fb3568b5d"
    "Linux-x86_64-Clang|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Linux-x86_64-Clang|iris/grid_8x8_z5.av1.iris|60be7028f44603bc3a995b1df741f009be21440176d1a1f54bba6e0fb3568b5d"
    "Linux-aarch64-Clang|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Linux-aarch64-Clang|iris/grid_8x8_z5.av1.iris|60be7028f44603bc3a995b1df741f009be21440176d1a1f54bba6e0fb3568b5d"
    # Pinned from the run at c1b004c (2026-11-28): the single plane's streams are macOS arm64's; the
    # Z-stack's differ on both Windows cells, whose libaom is compiled by clang-cl (D24).
    "Windows-AMD64-MSVC|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Windows-AMD64-MSVC|iris/grid_8x8_z5.av1.iris|d5c999a7cda1154b93690df552845c694dd6c335704498338fe9ac6c231c47c5"
    "Windows-AMD64-Clang|iris/grid_8x8.av1.iris|b8eb7f7a0f3f9d3e4f7bbd0aab927d64d8e2c16e243cbb8c1c2eefd8edd22051"
    "Windows-AMD64-Clang|iris/grid_8x8_z5.av1.iris|d5c999a7cda1154b93690df552845c694dd6c335704498338fe9ac6c231c47c5"
)

# What the goldens decode to, the same on every cell (ARCHITECTURE D27): AV1's decoding process is
# exact and OpenJPEG's lossless HTJ2K decode is exact; libjpeg-turbo at its default accurate DCT is
# held to the same, which every cell's run checks. <path>|<layer>|<SHA-256>: for a source, layer 0 and the RGBA its
# DICOM source reads, tile after tile in row order, each tile's planes in Z order; for a golden
# slide, each layer's tiles in row order, a JPEG tile as the RGB read_slide_tile returns and an AV1
# tile as each frame's 4:2:0 planes (Y, Cb, Cr, tightly packed) in stream order. "<slide>#read" is
# an AV1 layer as read_slide_tile returns it: RGB of the plane shown (the middle one, ARCHITECTURE D28). Also hosted as
# decoded.json beside the goldens, so every reader of them checks the same values.
set(DECODE_GOLDEN_PIXELS
    "src/grid_8x8/grid_8x8.dcm|0|3094f0f0760a8276fb298c340bec5eecbeb5f5b7235cc8b5e9b881c76282aa6d"
    "iris/grid_8x8.jpeg.iris|0|8f25189a01295ef427ad244e97ddf1d1f8467c91f30203abe50cd8f0c3ca365e"
    "iris/grid_8x8.jpeg.iris|1|6843daaed45de64150517a15fb4e325a67847e03e80d2eba6526e1af3a0a6c1c"
    "iris/grid_8x8.jpeg.iris|2|1e4607d5933769756a9a384db850656a31110f85282152cfde332802939e5dbc"
    "iris/grid_8x8.jpeg.iris|3|ec574d37c2418124b2b078c8c41e0c0c3f626519a0395a9b55e9605518b8b789"
    "iris/grid_8x8.av1.iris|0|e2c90f6ab6b44388ccc8cce5c7072711631471b127c159667f3ba9aad45aa42e"
    "iris/grid_8x8.av1.iris|1|8d92840113c77d280593721fa51d845ee7280b92eac8cb2cea1bc3ad6421723b"
    "iris/grid_8x8.av1.iris|2|e8d0eb18f8759f0b4a634a2a767a015a90d56266804298fa3ec37dbb04687062"
    "iris/grid_8x8.av1.iris|3|d3a5a554faea63ed9d288887c01b551d06dca57db1aec38942f8ce8a2d7a5eb9"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|0|4c167ab08ad36e00aa93e551da35453f9b8bf9b856c34c75cb8d4f8ee9b56dc1"
    "iris/grid_8x8_z5.av1.iris|0|436e42e244b7f67f03c717230096c569a8d8af94dbc18f236b05447dd88b4383"
    "iris/grid_8x8_z5.av1.iris|1|a3c13e3b818d29bfb2803dad026ec153b1c7d44092b8a7d7218f1d69d66322b7"
    "iris/grid_8x8_z5.av1.iris|2|89bc1bc23ce39831faf0f36868c90f326f71c755ef2a4633ffa881bf33a89686"
    "iris/grid_8x8_z5.av1.iris|3|3f4c9a5b7dce355d7a82f56b9bad87b8f4c105baf8b3e6af4c1935131e7330b9"
    "iris/step4/grid_8x8.jpeg.iris|0|3c83ff16c5ee4ac51c3a9087b3998fad455978dfe8f01c30c8ff0bc5076b26f5"
    "iris/step4/grid_8x8.jpeg.iris|1|6843daaed45de64150517a15fb4e325a67847e03e80d2eba6526e1af3a0a6c1c"
    "iris/step4/grid_8x8.jpeg.iris|2|ec574d37c2418124b2b078c8c41e0c0c3f626519a0395a9b55e9605518b8b789"
    "iris/step4/grid_8x8.av1.iris|0|ebb51a57524b652b0ecf3a1ed38a963b26f08c06266593c5d7561ff70bfbac5c"
    "iris/step4/grid_8x8.av1.iris|1|8d92840113c77d280593721fa51d845ee7280b92eac8cb2cea1bc3ad6421723b"
    "iris/step4/grid_8x8.av1.iris|2|d3a5a554faea63ed9d288887c01b551d06dca57db1aec38942f8ce8a2d7a5eb9"
    "iris/step4/grid_8x8_z5.av1.iris|0|69041b499975cf4d5aa45419e7eef4ba75ef7c369582b53e968c4f69d1132706"
    "iris/step4/grid_8x8_z5.av1.iris|1|a3c13e3b818d29bfb2803dad026ec153b1c7d44092b8a7d7218f1d69d66322b7"
    "iris/step4/grid_8x8_z5.av1.iris|2|3f4c9a5b7dce355d7a82f56b9bad87b8f4c105baf8b3e6af4c1935131e7330b9"
    "iris/grid_8x8.av1.iris#read|0|afeecc2d26eee0a642091862010c0547a7a6c55d8d47a7f2bcf7f99a736115c9"
    "iris/grid_8x8.av1.iris#read|1|f82c7bb06e09f412a9be2eb2962bc5e3e2bba86795bcf6dd14834fc3d9d036ec"
    "iris/grid_8x8.av1.iris#read|2|3b86f66a3c3de0b018f21c5fe80fb34ee80e463161e10acb483e26d19b712558"
    "iris/grid_8x8.av1.iris#read|3|a276cc5ed6adb0d1580962537c48558d553838192808a3004f4eccf6b0002ffc"
    "iris/grid_8x8_z5.av1.iris#read|0|d46e6d2c38a7b7a0667995cefb84c4d13bbcebad801bd35308cb67df55e3aae2"
    "iris/grid_8x8_z5.av1.iris#read|1|c6f437681459bb07dd433e531b140bc004a53afc6acd2be799d6b9e90c26a655"
    "iris/grid_8x8_z5.av1.iris#read|2|5df536e16912de4738225d96a343cf4f3d3481855f1219f8a5822d1573f03aeb"
    "iris/grid_8x8_z5.av1.iris#read|3|9303612a4bbad3cdadb75d0a98485224a9430adb5ea2cfa5606e33cc612d0cac"
    "iris/step4/grid_8x8.av1.iris#read|0|a06b9438fcfcb6098d38f32d2312fda13e18bd66b351eda6e1c9419b297170db"
    "iris/step4/grid_8x8.av1.iris#read|1|f82c7bb06e09f412a9be2eb2962bc5e3e2bba86795bcf6dd14834fc3d9d036ec"
    "iris/step4/grid_8x8.av1.iris#read|2|a276cc5ed6adb0d1580962537c48558d553838192808a3004f4eccf6b0002ffc"
    "iris/step4/grid_8x8_z5.av1.iris#read|0|69a53397ca9a354cd824fbec748552540dc258a8660092d67a1876e6c59a3b02"
    "iris/step4/grid_8x8_z5.av1.iris#read|1|c6f437681459bb07dd433e531b140bc004a53afc6acd2be799d6b9e90c26a655"
    "iris/step4/grid_8x8_z5.av1.iris#read|2|9303612a4bbad3cdadb75d0a98485224a9430adb5ea2cfa5606e33cc612d0cac"
)

# RTM Testing_05 (CipherGoldens_32.17): each cipher golden's scores against its source, as the encoder's
# log gave them when the golden was made (tools/decode_goldens/recipe.py scores): <golden>|<final PSNR,
# dB>|<final SSIM>|<PSNR with the model alone, dB>|<PSNR as decoded, dB>, over all 64 finest-layer
# tiles. The final scores are what a viewer draws with the model and the codebook before its slot
# format, the target a viewer's test holds its own drawing to. The two hosted goldens were encoded with the fp16
# model, whose inference since OrtInference_45.14 (2026-12-11) is ONNX Runtime's binary16 run, rounded as each
# machine's ONNX Runtime rounds it: a re-encode holds its model and final scores to FP16_PIN_TOLERANCE_* of these,
# and its decoded score exactly. encode/grid_8x8.av1.uint8 is the same source encoded as AV1 with the
# quantized model, whose integer inference gives the same bits on every machine, pinned exactly (2026-12-11,
# macOS arm64; no hosted file: the encode is the golden). All three made again 2026-12-11 with the trainer's batches of
# whole tiles (TileBatched_45.17); the final SSIM is the SSIM graph's (ScoreOnce_45.5), asked for with --ssim on. All
# three made again 2026-12-14 with the model and codebook fitted to each value's tissue weight (TissueWeighted_47.7), on
# Windows 11 x64 (clang-cl; the earlier set's encode there gave its scores exactly). The two AV1 rows made again there
# 2026-12-27 with the tiles' U and V rounded (ChromaRounded_50), the JPEG golden the same bytes; the quantized row's scores
# are the same on macOS arm64.
set(DECODE_GOLDEN_CIPHER_SCORES
    "cipher/grid_8x8.jpeg.cpu.iris|37.4354|0.964250|37.3722|35.7714"
    "cipher/grid_8x8.av1.cpu.iris|38.5959|0.971800|38.5902|37.0205"
    "encode/grid_8x8.av1.uint8|38.2285|0.968885|38.2030|37.0205"
)

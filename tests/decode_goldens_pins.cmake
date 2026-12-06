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
    "Darwin-arm64-AppleClang|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Darwin-arm64-AppleClang|iris/grid_8x8.av1.iris|feaf5e4dc0c2e633bb7e755f9a7f5f2dd0f3292492e6a79865630c7d26a6afcf"
    "Darwin-arm64-AppleClang|iris/grid_8x8_z5.av1.iris|4c4401512230c8b1d92f941d54d8496ca0bde2fd47cc349fa6882b6feb344a8f"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8.av1.iris|91d2d06f368e1e1ead84be3f1ca971773e5ee494e37ef838abc19b4a831d55d6"
    "Darwin-arm64-AppleClang|iris/step4/grid_8x8_z5.av1.iris|9d46d7ea83ec873f83d554d9a42c37f8f8b1e72276163126ec797cde9d22f363"
    # Pinned from pull request 11's first CI run (2026-11-28), moved with the set regenerated 2026-11-29:
    # the JPEG files byte for byte macOS arm64's.
    "Linux-x86_64-GNU|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Linux-x86_64-GNU|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    "Linux-x86_64-Clang|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Linux-x86_64-Clang|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    "Linux-aarch64-Clang|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Linux-aarch64-Clang|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    # Pinned from the run at c1b004c (2026-11-28), moved with the set regenerated 2026-11-29: the JPEG
    # files byte for byte macOS arm64's.
    "Windows-AMD64-MSVC|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    "Windows-AMD64-Clang|iris/grid_8x8.jpeg.iris|837fae429f8619afe6ae2d0e9209ec89cba2a04fa32628f1a21a5ec602dc64ba"
    "Windows-AMD64-Clang|iris/step4/grid_8x8.jpeg.iris|1377d931767cad2a82e832887c943fda55731ae310f705871b29625f404d934f"
    # The Windows cells' AV1 encodes, recorded from a Windows 11 x64 run (Ryzen 7 5800X) at a9aadc0,
    # 2026-12-06; MSVC's and clang-cl's agree byte for byte, the single-plane files with macOS arm64's.
    "Windows-AMD64-MSVC|iris/grid_8x8.av1.iris|feaf5e4dc0c2e633bb7e755f9a7f5f2dd0f3292492e6a79865630c7d26a6afcf"
    "Windows-AMD64-MSVC|iris/grid_8x8_z5.av1.iris|2db909205d4e3b3f6d18868fe8eccb7a15393cb57a84811c8f79fd4aaba03ac7"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8.av1.iris|91d2d06f368e1e1ead84be3f1ca971773e5ee494e37ef838abc19b4a831d55d6"
    "Windows-AMD64-MSVC|iris/step4/grid_8x8_z5.av1.iris|fe24475de1b8fc67221e1c81dc912ffa36c4cb5d632fd2d7450d71cd63c9a712"
    "Windows-AMD64-Clang|iris/grid_8x8.av1.iris|feaf5e4dc0c2e633bb7e755f9a7f5f2dd0f3292492e6a79865630c7d26a6afcf"
    "Windows-AMD64-Clang|iris/grid_8x8_z5.av1.iris|2db909205d4e3b3f6d18868fe8eccb7a15393cb57a84811c8f79fd4aaba03ac7"
    "Windows-AMD64-Clang|iris/step4/grid_8x8.av1.iris|91d2d06f368e1e1ead84be3f1ca971773e5ee494e37ef838abc19b4a831d55d6"
    "Windows-AMD64-Clang|iris/step4/grid_8x8_z5.av1.iris|fe24475de1b8fc67221e1c81dc912ffa36c4cb5d632fd2d7450d71cd63c9a712"
)

# This build's AV1 tile streams of the sampled full-resolution source tiles (tiles 0, 27, 36 and 63),
# encoded at the goldens' quality 90 and effort 0, concatenated and hashed: <platform>|<golden>|<SHA-256>.
# On macOS arm64, which made the goldens, each equals the hash of the golden's own stored streams.
set(DECODE_GOLDEN_TILE_ENCODES
    "Darwin-arm64-AppleClang|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Darwin-arm64-AppleClang|iris/grid_8x8_z5.av1.iris|f113f324b61dd22ac53b7e08ea028b75fcc3e8eefae00c29f2b1f4f430441799"
    # Pinned from pull request 11's first CI run (2026-11-28): x86_64 and arm64 write the sampled tiles'
    # streams byte for byte as macOS arm64 does (Av1CrossArchitecture_27.6).
    "Linux-x86_64-GNU|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Linux-x86_64-GNU|iris/grid_8x8_z5.av1.iris|f113f324b61dd22ac53b7e08ea028b75fcc3e8eefae00c29f2b1f4f430441799"
    "Linux-x86_64-Clang|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Linux-x86_64-Clang|iris/grid_8x8_z5.av1.iris|f113f324b61dd22ac53b7e08ea028b75fcc3e8eefae00c29f2b1f4f430441799"
    "Linux-aarch64-Clang|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Linux-aarch64-Clang|iris/grid_8x8_z5.av1.iris|f113f324b61dd22ac53b7e08ea028b75fcc3e8eefae00c29f2b1f4f430441799"
    # Pinned from the run at c1b004c (2026-11-28): the single plane's streams are macOS arm64's; the
    # Z-stack's differ on both Windows cells, whose libaom is compiled by clang-cl (D24).
    "Windows-AMD64-MSVC|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Windows-AMD64-MSVC|iris/grid_8x8_z5.av1.iris|590a63ded1f1944e9a0573805419a30199519383b5352e9a841661544fca0b49"
    "Windows-AMD64-Clang|iris/grid_8x8.av1.iris|a0b6927636bedc33b66c7f6319036da73dab9908e91b90d8b606456b052d0763"
    "Windows-AMD64-Clang|iris/grid_8x8_z5.av1.iris|590a63ded1f1944e9a0573805419a30199519383b5352e9a841661544fca0b49"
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
    "iris/grid_8x8.av1.iris|0|51a6de24d809285b5ba8f8307e8a6886bf876cea7c7fb5ba0f08f0eb4b80986a"
    "iris/grid_8x8.av1.iris|1|21c6e4ac05bba6590945ee60acc6f09486fb3a9d8fa3ed49b08576ec2c28f1e0"
    "iris/grid_8x8.av1.iris|2|e159a67c260cd4f192dc0ad759b32644a9b7904c16dc3df53d5b04ab6f30d8d3"
    "iris/grid_8x8.av1.iris|3|90b09019703f70a89825ba466281700082dbebd64777f9f676ad0314bff545fb"
    "src/grid_8x8_z5/grid_8x8_z5.dcm|0|4c167ab08ad36e00aa93e551da35453f9b8bf9b856c34c75cb8d4f8ee9b56dc1"
    "iris/grid_8x8_z5.av1.iris|0|862a239acbe16053a954098e1c8fa6bb8a46ce25e0b8da48b55aacefb755a025"
    "iris/grid_8x8_z5.av1.iris|1|b67027288fd29f1149b89b858ac8a3472d2e0fbeb2ac8d4b73b8802513b150aa"
    "iris/grid_8x8_z5.av1.iris|2|766ee4f21e2ca5c42620de278603c7dc1b5875dc7b45c0c28334dbb3e7f24dc0"
    "iris/grid_8x8_z5.av1.iris|3|c7888d156c2d58a73702008233cf174192c1a8bb778b6a45896b4a3ef36749fe"
    "iris/step4/grid_8x8.jpeg.iris|0|3c83ff16c5ee4ac51c3a9087b3998fad455978dfe8f01c30c8ff0bc5076b26f5"
    "iris/step4/grid_8x8.jpeg.iris|1|6843daaed45de64150517a15fb4e325a67847e03e80d2eba6526e1af3a0a6c1c"
    "iris/step4/grid_8x8.jpeg.iris|2|ec574d37c2418124b2b078c8c41e0c0c3f626519a0395a9b55e9605518b8b789"
    "iris/step4/grid_8x8.av1.iris|0|5a51053e0a331b81304e4e429841cba60ce080d1c5777b247cf7371a4c47d07e"
    "iris/step4/grid_8x8.av1.iris|1|21c6e4ac05bba6590945ee60acc6f09486fb3a9d8fa3ed49b08576ec2c28f1e0"
    "iris/step4/grid_8x8.av1.iris|2|90b09019703f70a89825ba466281700082dbebd64777f9f676ad0314bff545fb"
    "iris/step4/grid_8x8_z5.av1.iris|0|ebe17d0949976bda03ef58356035b41ef24f5ad8599d922ac68a59b51091e698"
    "iris/step4/grid_8x8_z5.av1.iris|1|b67027288fd29f1149b89b858ac8a3472d2e0fbeb2ac8d4b73b8802513b150aa"
    "iris/step4/grid_8x8_z5.av1.iris|2|c7888d156c2d58a73702008233cf174192c1a8bb778b6a45896b4a3ef36749fe"
    "iris/grid_8x8.av1.iris#read|0|733a4900238ecd4b87211e775b612a4c6a0c8b4eb61508b808c80e65153dbf17"
    "iris/grid_8x8.av1.iris#read|1|5ce02c537eb9d6cab1ebdd67e5b7cd6391a54ecf16f6be81854a34cdc99e3754"
    "iris/grid_8x8.av1.iris#read|2|b060d63b9e38c73045762b7ac842b8c8a9049e613513aa77dd4299133018eaf2"
    "iris/grid_8x8.av1.iris#read|3|6077fd2abd013b1ff975cb3b436a59bbb6ada5ab9711f1df981b3b0e6a8b43bb"
    "iris/grid_8x8_z5.av1.iris#read|0|96a5aa8635fc46f27bfa1c91acf2be17092f2af5b76166c222ecd07363f245cc"
    "iris/grid_8x8_z5.av1.iris#read|1|f10e67a8f6ee77c25ba614564ddd6ea72d80fa40507258e5cb54b02eb5420404"
    "iris/grid_8x8_z5.av1.iris#read|2|4c5154746762a98e7aef3ffcda3ca4cacb712852eb0ccf3665acb46078fe26a1"
    "iris/grid_8x8_z5.av1.iris#read|3|0eae92201b88bb2479a9f0619f30006d3a692b1e2c46a263e01950dccb5853b6"
    "iris/step4/grid_8x8.av1.iris#read|0|363358176c8650fdc6fec75ed841441fb9531d6602f966fe80ffd05bba6ef66e"
    "iris/step4/grid_8x8.av1.iris#read|1|5ce02c537eb9d6cab1ebdd67e5b7cd6391a54ecf16f6be81854a34cdc99e3754"
    "iris/step4/grid_8x8.av1.iris#read|2|6077fd2abd013b1ff975cb3b436a59bbb6ada5ab9711f1df981b3b0e6a8b43bb"
    "iris/step4/grid_8x8_z5.av1.iris#read|0|d79ddef44c36d0342a819252630cb441af9f666ee7b93d1f607cd667b15c0e51"
    "iris/step4/grid_8x8_z5.av1.iris#read|1|f10e67a8f6ee77c25ba614564ddd6ea72d80fa40507258e5cb54b02eb5420404"
    "iris/step4/grid_8x8_z5.av1.iris#read|2|0eae92201b88bb2479a9f0619f30006d3a692b1e2c46a263e01950dccb5853b6"
)

# RTM Testing_05 (CipherGoldens_32.17): each cipher golden's scores against its source, as the encoder's
# log gave them when the golden was made (tools/decode_goldens/recipe.py scores): <golden>|<final PSNR,
# dB>|<final SSIM>|<PSNR with the model alone, dB>|<PSNR as decoded, dB>, over all 64 finest-layer
# tiles. The final scores are what a viewer draws with the model and the codebook before its slot
# format, the target a viewer's test holds its own drawing to.
set(DECODE_GOLDEN_CIPHER_SCORES
    "cipher/grid_8x8.jpeg.cpu.iris|37.5298|0.964540|37.4772|35.7714"
    "cipher/grid_8x8.av1.cpu.iris|38.5730|0.971538|38.5692|36.8818"
)

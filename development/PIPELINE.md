# Pipeline

How Iris-Slide's dependencies are pinned and built, how CI caches them, and
how pull requests are reviewed. Set by VcpkgCaching_2 (2026-11-24); rule 10 by
ReviewBot_17.8 (2026-11-24), amended by DevelopmentSplit_21 (2026-11-27). The
family's general CI-runner rules are kept privately, and the review bot's
findings name the rule they apply; these are the rules specific to this
repository, numbered so a commit or a comment can cite one.

```mermaid
flowchart LR
    M["vcpkg.json<br/>ports/ · triplets/"] --> T["cmake/toolchains/vcpkg.cmake"]
    B["scripts/bootstrap_vcpkg.cmake<br/>scripts/bootstrap_emsdk.cmake"] --> T
    T -->|"restore or build"| S[("the cache bucket<br/>iris-slide/")]
    P["CMakePresets.json"] --> T
    W["_build.yml<br/>one per cell"] --> P
    A[".github/actions/caches<br/>scripts/ci_caches.cmake"] --> S
    W --> A
    W --> R["scripts/cache_report.cmake"]
    W -->|"ctest -R decode_goldens_fetch"| G["scripts/fetch_decode_goldens.cmake<br/>tests/decode_goldens.cmake"]
    G -->|"by size and SHA-256"| H[("examples.iris.aptix.bio<br/>decode-goldens/")]
    W --> K[("the goldens cache<br/>build/ci/goldens, keyed by the pins and the cell")]
```

## Rules

1. **One manifest.** Every library Iris-Slide builds against, first-party and
   third-party, comes from `vcpkg.json` and is found with
   `find_package(<package> CONFIG REQUIRED)`. Nothing is fetched at configure:
   no FetchContent, no ExternalProject, no download in a CMake file
   (`tools/workflow_lint.py` refuses `ExternalProject_Add`); the one `file(DOWNLOAD)`
   is the test goldens' (rule 11). The library, the
   encoder, the Python modules and the JavaScript module share it; a CMake
   option selects a manifest feature (`library`, `encoder`,
   `python`, `tests`; `open-gpu`, which `IRIS_SLIDE_OPEN_GPU` selects, on by default, for the open
   build's Vulkan video encode in `src/video-ext/`, ARCHITECTURE D49).
2. **vcpkg is pinned by its baseline.** `builtin-baseline` is the one vcpkg
   commit. The toolchain fetches vcpkg at it into `dependencies/vcpkg`
   (`scripts/bootstrap_vcpkg.cmake`) and refuses a vcpkg at another commit,
   since another commit changes every package's ABI hash and so misses every
   cached package. The fetch is a treeless partial clone: the overrides read
   old port trees from vcpkg's history, which a shallow clone lacks. The bootstrap reads each override's port tree itself, so vcpkg finds them
   local: vcpkg's own git, run with a cleaned environment, could not resolve
   github.com on Blacksmith's Windows runner. The toolchain ignores
   `VCPKG_ROOT`, which Visual Studio's environment points at its bundled vcpkg.
3. **Each direct dependency states its version** by an override in
   `vcpkg.json`, or by its overlay port in `ports/`. Third-party versions equal
   Iris-Headers' `cmake/dependencies.cmake` where vcpkg has them (table
   below); that file's duplicate pins go once Iris-Headers' consumers read
   them from here (PortsPinMain_17.6).
4. **First-party repositories are ports pinned by commit.** `ports/iris-headers`,
   `ports/iris-file-extension` and `ports/iris-htj2k` fetch one commit's archive and check its
   SHA-512. A change across repositories is pinned to the paired branch's
   commit until it merges, then to main's. To build against a local checkout
   instead, `scripts/local_ports.cmake` writes overlay ports whose source is
   that checkout, passed as `-DVCPKG_OVERLAY_PORTS`; the checkout's commit and
   uncommitted changes are written into the port, so a package built from
   other source is never restored for it. Iris-Headers' downstream cell builds
   Iris-Slide this way.
   One exception, D31: a parent CMake project that has made Iris-Headers and IFE from
   source, and defines `irisheaders_SOURCE_DIR` and their targets before it adds
   Iris-Slide, has its own copies used in place of these ports, pinned by the parent;
   `parent_build_names_its_target` checks the refusal when a target is missing.
   A second exception, D42's amendment of 2026-12-11: a parent build that defines the encoder's device hooks
   (`IRIS_CORE_DEVICE_ACTIVE`) names its device library by `IRIS_SLIDE_DEVICE_CMAKE`, a CMake file of its own that sets
   `IRIS_SLIDE_DEVICE_HOOKS_LIBRARY`, and the encoder links that library. It is the parent's code, built and pinned by
   the parent, so it is outside `vcpkg.json`; the open build sets neither and links no such library, and a file that
   sets no library is refused by name at configure.
5. **Prebuilt over built.** Every package is static and release-only (`triplets/`). On Windows,
   aom and OpenJPEG are compiled by Visual Studio's clang-cl and every other package by MSVC: MSVC 19.44
   (Visual Studio 2022 17.14) miscompiles libaom's inter-frame mode search into an aligned SSE
   load from a misaligned stack slot (ZStackWindowsCrash_27.19), and OpenJPEG's SSE2 wavelet paths are
   gated on `__SSE2__`, which MSVC never defines for x64, so MSVC's build of it runs the scalar wavelet
   (amended 2026-12-13). aom's compiler is named by a
   chainloaded toolchain (`triplets/toolchains/x64-windows-clang-cl.cmake`), so vcpkg detects
   clang-cl and aom's package hash follows the clang-cl binary (AomCompilerHash_27.20). The encoder
   read vendor slide files through OpenSlide until its rebuild (decided 2026-11-27, ARCHITECTURE
   D14); OpenSlide left the build with it, and a vendor source returns as a Source module.
6. **The store.** CI keeps vcpkg's packages and the compiler's objects (sccache)
   in the cache bucket (repository variable `IRIS_SLIDE_CACHE_BUCKET`), under
   `iris-slide/` only: `iris-slide/vcpkg/` and `iris-slide/sccache/` are
   main's, written only by `cache.yml` on main;
   `iris-slide/pr/...` is the pull requests' quarantine, which main and
   releases never read and which is deleted 7 days after it was written. Each
   package and object is uploaded as it is built, so a failed job still speeds
   up the next. Access per run (`scripts/ci_caches.cmake`): `quarantine` for
   pull requests and checks, `read` for releases, `write` for `cache.yml`, and
   `none` for a pull request from a fork, which GitHub gives no sign-in and
   which builds without the store; a public bucket was refused because anyone
   could then download from it at Aptix's expense.
7. **Google decides the account.** The job signs in by workload identity
   federation with no stored key (`tools/cloud_federation.sh`): a provider that
   admits only this repository, by repository ID and owner ID; the reader for
   every run, the writer only for `cache.yml` on `refs/heads/main`. The pool
   may host other repositories' providers, so Iris-Slide's attribute names are
   prefixed `iris_slide_` and no other provider can map them. The workflows
   read the provider, the project, the bucket and the two accounts' addresses
   from the repository variables `IRIS_SLIDE_GCP_PROVIDER`,
   `IRIS_SLIDE_GCP_PROJECT`, `IRIS_SLIDE_CACHE_BUCKET`,
   `IRIS_SLIDE_CACHE_READER` and `IRIS_SLIDE_CACHE_WRITER`, and fail naming
   each one that is unset; a pull request from a fork needs none of them.
   `tools/cloud_federation.sh` takes the last four from its environment and
   prints all five for `gh variable set`. Since 2026-11-27 no tracked file
   names the bucket or an account, since a public file names no internal
   infrastructure (`tools/tests/test_review_configuration.py`, PublicNames).
8. **A broken cache fails the job.** `scripts/cache_report.cmake` runs after
   every build, whatever its outcome: one line per cache on the run's summary
   page, and a failure on a binary-cache error, an empty install log, no
   compile through sccache, any sccache read or write error, or lookup errors
   with no hit or above one compile in twenty.
9. **One reusable build, CMake does the work.** `_build.yml` configures, builds
   and packages one cell and is called once per cell (a platform, and on
   Windows a compiler); Linux runs first,
   Windows and macOS only after it passes. Windows is two cells, one per compiler
   (`cl` and `clang-cl`, D21); `scripts/clang_cl_path.cmake` puts Visual Studio's
   clang-cl on the ClangCL cell's PATH. Each `run:` step is one command, at
   most `MAX_RUN_LINES` (2) lines (`tools/workflow_lint.py`): a preset, or
   `cmake -P scripts/<name>.cmake`, which is the same on every operating
   system's shell and is tested in `tools/tests`.

10. **Every pull request from an Aptix-Bio branch is reviewed by the review bot.**
    `.github/workflows/review.yml` runs the Aptix review bot on every non-draft
    pull request whose head branch is in this repository, against
    `.github/review/rubric.toml`; the bot ticks the template's "Agent review"
    boxes (`.github/pull_request_template.md`), posts one comment, and fails the
    `code-review` check on a failed blocking item. The trigger is
    `pull_request_target`, so GitHub runs the workflow, and the bot reads the
    rubric, its reference files and `.github/CODEOWNERS`, as the default branch
    holds them, and the shared items, the family's general rules, the plans and
    Iris-Slide's own review items, which are kept privately, from its own
    checkout: a pull request cannot change the rules it is judged by. The rubric names those by file name alone
    (`cmake/check_review_configuration.cmake` holds this). Since
    that trigger gives the run the repository's secrets and a token that can
    write, each job checks out only the default branch's commit and the bot's
    pinned commit, and the bot reads the pull request's diff through the API as
    data; nothing from the head is checked out or run. The job that holds the
    model key reads only; the job that writes to the pull request never sees
    the key. The bot is kept in a private repository, and GitHub lets only
    private repositories use an action from a private repository
    ([GitHub, "Allowing access to components in a private repository"](https://docs.github.com/en/repositories/managing-your-repositorys-settings-and-features/enabling-features-for-your-repository/managing-github-actions-settings-for-a-repository),
    read 2026-11-24): each job checks the bot out at the commit
    `GOVERNANCE_COMMIT` names with the secret `GOVERNANCE_READ_TOKEN`, a token
    that can read that repository's contents and the privately kept rules and
    plans and nothing else, passed to that checkout step and, as
    `planning-token`, to the bot's action, which fetches the rules and plans
    read-only; it reaches no other step and is not persisted. The model key is the secret
    `ANTHROPIC_KEY`. A job whose secret is unset fails naming it
    (`cmake/require_settings.cmake`). The workflow is the review workflow
    every public Aptix repository runs, apart from comments and product text.

    **Forks.** A pull request from a fork is not reviewed by the model: under
    `pull_request_target` its run would hold the secrets while the model reads
    text the fork's author wrote. Both review jobs are skipped and the job
    "Fork pull requests get no model review" leaves a notice on the run. A
    maintainer reviews such a change by pushing its commits to an Aptix-Bio
    branch and opening a pull request from there, which the bot reviews.

    **Where to read a review:** each job's log (every line starts
    `review_bot:`), the run's summary page, the bot's comment on the pull
    request, and the `review-verdict` artifact (the full record, kept 90 days).
    `cmake/check_review_configuration.cmake`, in the `lint` job of `ci.yml`,
    holds the workflow's properties and the steps it shares with the other
    repositories; `tools/tests/test_review_configuration.py` holds the rubric,
    the template and the step order.

    ```mermaid
    flowchart LR
        PR["pull request<br/>from an Aptix-Bio branch"] -->|pull_request_target| W["review.yml<br/>as the default branch holds it"]
        F["pull request<br/>from a fork"] -->|pull_request_target| N["notice only"]
        W --> R["1. Aptix Review Agent<br/>ANTHROPIC_KEY · read-only"]
        W --> C["2. Update PR from Agent<br/>no key · pull-requests: write"]
        G[("review bot<br/>pinned commit")] -->|"GOVERNANCE_READ_TOKEN<br/>checkout and planning-token"| R
        G -->|"GOVERNANCE_READ_TOKEN<br/>checkout and planning-token"| C
        D[("default branch<br/>rubric · references · CODEOWNERS")] --> R
        D --> C
        R -->|"verdict artifact"| C
        C -->|"boxes · comment · check"| PR
    ```

11. **The decode goldens are a test's download.** `tests/decode_goldens.cmake` pins the hosted
    goldens (ARCHITECTURE D27) by size and SHA-256; `scripts/fetch_decode_goldens.cmake` fetches
    them into `build/<preset>/goldens` as the `decode_goldens_fetch` test, so a configure stays
    offline (rule 1). It keeps a file whose hash already matches and renames each download into
    place only once its hash is checked. The `decode_golden_*` and `encode_goldens` tests need it
    (a CTest fixture), so a plain `ctest` fetches first; each check is its own test, and the `ci`
    test preset runs four at once, the vCPUs of the Linux and Windows runners, the smallest. The
    whole AV1 encodes (`encode_goldens_full`, label `full`) run on request, `ctest --preset
    goldens-full`, which `_build.yml` runs on a `ci` run started by hand. The decoded-pixel and encode pins are
    `tests/decode_goldens_pins.cmake`, apart from the download pins, so pinning a new cell's
    encodes leaves the download pins, and the cache keyed on them, unchanged. `_build.yml`
    restores the folder at the top of the job by a key of the download pins' hash and the cell,
    runs the fetch test as its own step and saves the folder straight after it, before the suite
    can fail. The host refuses a client that sends no User-Agent of its own, so the fetch sends
    one. A cell whose build and CPU path has no encode pins fails `encode_goldens` and the sampled
    tile tests naming the hashes its encode gave, which are pinned from that run. A regenerated
    set replaces the hosted files under `decode-goldens/`, and its pins change in the same commit,
    so the cache key moves with them. *Amended 2026-12-11:* hosted goldens change as the format, the
    models and the features improve, and each change is proven: the commit that moves a pin adds a row
    to `tests/decode_goldens_log.md` for each changed golden, its size and SHA-256 before and after, the
    reason, and the evidence that the new file is equivalent to the old (the same decoded pixels, the
    same scores, or scores within a tolerance the test names), or the measured difference where the
    change is meant; a pin moved with no row fails review.
12. **The goldens' recipe is a developer's tool, pinned apart.** `tools/decode_goldens/` makes the
    decode goldens again from their lossless source (ARCHITECTURE D27). Its convert, window and
    sources steps import pydicom, imagecodecs, numpy and Pillow, pinned in
    `tools/decode_goldens/requirements.txt` and installed into a virtual environment of their
    own, since vcpkg packages none of the four and the recipe is run by hand. No build and no CI
    job installs them: the library's dependencies stay rule 1's, and CI runs only the recipe's
    tests, which use the standard library alone. The source's download by `idc-index` is pinned
    by version in the recipe's README, and the downloaded file is checked by its SHA-256.
13. **The Python binding is tested on one Linux cell, its stubs checked.** The `python` job of
    `ci.yml` calls `_build.yml` with the `ci-python` preset: Python 3.14.6 from
    `actions/setup-python`, the interpreter the committed stubs were generated with, since
    pybind11-stubgen's text can depend on it; `scripts/python_venv.cmake` makes
    `build/ci-python-venv` from `python/requirements-ci.txt` (numpy and pybind11-stubgen, pinned by
    version and SHA-256 and installed with `--require-hashes`, neither a library Iris-Slide builds
    against, so outside rule 1); the preset builds the modules against that interpreter and installs
    them into it, and its test preset runs the
    binding's tests and `python_stubs_current`, which fails when a stub under `python/Iris/` differs
    from what the `python_stubs` target generates from the installed modules
    (`scripts/check_python_stubs.cmake`). The stubs are committed because the wheel installs them
    from the source tree and the generator must import the built module, which a cross-built wheel
    cannot. The decode goldens are restored, fetched and saved as rule 11 says, under a key that
    names the cell's preset, so the `python` cell and the gcc cell save different keys.
14. **Every test has a timeout, 3 minutes by default** (decided 2026-12-12 by the maintainer: an
    encode is held to 3 minutes a slide). Every test, C++ and Python, has the TIMEOUT
    `IRIS_SLIDE_TEST_TIMEOUT`, a cache setting of 180 seconds that a sanitizer's tree raises, since its
    tests run many times slower (`iris_slide_cap_tests` and the Catch2 discovery's PROPERTIES), and every
    test preset a 180-second execution timeout, the `tsan` preset's 1,800 seconds and the `asan` preset's 900 (rule 15), so a test that
    hangs fails by its timeout instead of holding a run for ctest's default of 1,500 seconds;
    `every_test_is_capped` lists the tests with `ctest --show-only=json-v1` and fails naming any
    without that timeout (`tests/check_test_timeouts.cmake`). A test that encodes on several workers is given the
    PROCESSORS it keeps busy (EncodeTestsCores_47.26, 2026-12-16): 4 for each Catch2 case tagged
    `[trains_reference_model]`, which trains the reference model on its encode's 4 workers, and every core of the host for
    the cipher's round trips and the command's default encode, which run at the encoder's default concurrency. A parallel
    run then holds a test to its own cores, in place of four such tests sharing a 4-vCPU runner's 4 cores, which ran each
    about four times as long as alone and failed 12 at the cap on Linux arm64.
15. **The sanitizer trees build the ports Iris-Slide shares code with sanitized** (Presets_1.2, 2026-12-12).
    `cmake --workflow --preset tsan` configures `build/tsan`, builds it and runs every test but the
    real-slide and full-encode ones, on macOS and Linux. The preset sets `IRIS_SLIDE_SANITIZER`, and the
    toolchain links the host triplet's sanitized variant, `<host triplet>-tsan` (`arm64-osx-tsan`,
    `x64-linux-tsan`, `arm64-linux-tsan`), refusing by name a sanitizer with no triplet. Iris-Slide and,
    on Linux, every port (`triplets/toolchains/linux-clang.cmake`) are compiled by Clang, so one sanitizer
    runtime is linked: a port compiled by GCC would bring GCC's, which does not mix with Clang's. Linux needs Clang's sanitizer runtimes beside Clang (Ubuntu 24.04: `clang`, `clang-tools-18`, for `clang-scan-deps`, and `libclang-rt-18-dev`). The triplet compiles
    abseil, protobuf, utf8-range and ONNX with `-fsanitize=thread`, as Iris-Slide's code is compiled,
    because protobuf's headers add a member to every generated message under ThreadSanitizer: a message
    compiled into Iris-Slide's code and the same message compiled into an uninstrumented ONNX library
    differ in size, and the writer of a slide's model then writes past an allocation and crashes. It
    compiles Iris-Headers and the Iris File Extension the same way, so a race in the queue, the thread pool
    or the parser is reported, and volk and vk-bootstrap, whose process-wide Vulkan function pointers the video
    device's threads share (ARCHITECTURE D49); every other port is uninstrumented, for speed. The reference model's
    per-cell arithmetic is left unchecked (`cmake/sanitizers/thread_ignorelist.txt`), since each call works
    on arrays of its own and, checked, it ran four training tests past 1,800 seconds. The tree is
    RelWithDebInfo, every test's timeout 1,800 seconds, eight tests at once. Its test preset names
    `cmake/sanitizers/thread_suppressions.txt`, which drops a race report one of whose stacks passes through
    ONNX Runtime: that library is uninstrumented, so on Linux its own threads' allocations and copies are
    reported as races (macOS ignores an uninstrumented library's accesses by default), and Iris-Slide calls it
    only through the synchronous Session::Run. On Linux arm64 the tree leaves Highway's SVE targets out
    (`HWY_DISABLED_TARGETS`, CMakeLists.txt), since Clang 18's ThreadSanitizer pass stops on their scalable
    vectors; NEON stays. A tree of its own keeps its
    packages in its own `vcpkg_installed`, since a second tree's configure that shares the folder
    reinstalls it for that tree's triplet.

    `cmake --workflow --preset asan` does the same in `build/asan` under AddressSanitizer and
    UndefinedBehaviorSanitizer, any undefined behavior ending its test (`-fno-sanitize-recover=all`). Its
    triplet, `<host triplet>-asan`, compiles the same six ports with `-fsanitize=address`, because
    protobuf's containers mark their unused capacity for AddressSanitizer and their inline templates are
    compiled into both the library and Iris-Slide's code: compiled one way only, a container grown by one
    side and read by the other is reported as an overflow that is no fault. Every test's timeout is 900
    seconds. No CI cell runs either tree yet.

## Pins

Read 2026-11-24 from vcpkg's registry at the baseline (`versions/`,
https://github.com/microsoft/vcpkg/tree/9eec002df1cd109f8f104cd966a763daf9751489)
and from each upstream's release.

| Dependency | Pinned | Iris-Headers pins | Source |
|---|---|---|---|
| vcpkg | `9eec002df1cd109f8f104cd966a763daf9751489` | — | release 2026.10.16, https://github.com/microsoft/vcpkg/releases/tag/2026.10.16 |
| Highway | 1.2.0 (override; floor 1.2.0) | 1.2.0 (floor 1.2) | vcpkg `versions/h-/highway.json` |
| libjpeg-turbo | 3.2.0#1 | 3.2.0 | vcpkg baseline |
| libavif | 1.4.2#1, feature `aom` (aom from the overlay below, libyuv 1916 from the baseline) | v1.4.2 | vcpkg baseline; the source build used aom and libyuv too |
| libaom | 3.15.3 (overlay `ports/aom`: vcpkg's own port at microsoft/vcpkg `dee3416740`, 2026-11-02, unchanged; feature `encoder`), its source pinned by git commit `b141d9c45db236335351c8a4b2a14b3ade27c937` (tag v3.15.3), a content-addressed pin, through `vcpkg_from_git`, since aomedia.googlesource.com serves no fixed archive to hash; compiled on Windows by Visual Studio's clang-cl (`triplets/x64-windows-static-md.cmake`, rule 5) | — | D22; the baseline carries 3.15.2 and no vcpkg release carries 3.15.3 yet (latest 2026.10.16, read 2026-11-27); BSD-2-Clause AND BSD-3-Clause AND MIT AND ISC, as the port declares for libaom and the third-party code it bundles, with the AOM Patent License 1.0; the overlay goes once a release carries 3.15.3 |
| libyuv | 1916 (override, feature `encoder`) | — | vcpkg baseline; converts AV1 tiles to 4:2:0 (D22) |
| dav1d | 1.5.4 (override, feature `library` since 2026-11-28, `tests` before; overlay `ports/dav1d`: vcpkg's port plus a CMake config, `unofficial::dav1d::dav1d`, as libdicom's) | — | vcpkg baseline; BSD-2-Clause and ISC; decodes AV1 tiles (D28) and, in the tests, every frame the encoder writes (D22) |
| libpng | 1.6.50 (override) | v1.6.50 | vcpkg `versions/l-/libpng.json` (baseline 1.6.59) |
| zlib | 1.3.2#2 (baseline; libpng's dependency) | zlib-ng 2.3.3 | **differs**: vcpkg's libpng depends on the `zlib` port; zlib-ng's port builds its zlib-compatible library only when a triplet sets `ZLIB_COMPAT`, and the `zlib` port would still be installed for libpng. Ends with libpng (PngRemoved_4) |
| libdicom | 1.3.0#1 (overlay: vcpkg's port plus a CMake config) | v1.3.0 | vcpkg baseline |
| OpenJPEG | 2.5.4 (override, feature `encoder`, no default features) | — | vcpkg baseline; BSD-2-Clause; decodes JPEG 2000 and, since 2.5.0, HTJ2K (OpenJPEG NEWS, https://github.com/uclouvain/openjpeg/blob/v2.5.4/NEWS.md, read 2026-11-27); released September 2025 (ARCHITECTURE D17) |
| ONNX | 1.19.0 (override, feature `encoder`; with protobuf 6.33.4#2 (override) and its abseil 20260107.1#3 from the baseline) | — | vcpkg baseline (`versions/o-/onnx.json`, `versions/p-/protobuf.json`, read 2026-12-11); Apache-2.0 (ONNX), BSD-3-Clause (protobuf), Apache-2.0 (abseil); the encoder writes the slide's model as ONNX's own `ModelProto` (OnnxThroughOnnx_45.20), in place of a protobuf writer of Iris-Slide's own; ONNX Runtime's own writer orders a model's initializers differently run to run (measured 2026-12-11), which would break byte-identical encodes (D24); a reader of slides links neither; vcpkg needs `pkg-config` to build abseil |
| Vulkan-Headers | 1.4.363.0 (override) | vulkan-sdk-1.4.363.0 | vcpkg baseline |
| glslang | 16.4.0 (override, feature `open-gpu`, a host tool) | — | vcpkg baseline (vcpkg's `ports/glslang`: KhronosGroup/glslang, tag 16.4.0, the archive's SHA-512 checked; read 2026-12-17); its compiler, glslangValidator, the `tools` feature; its LICENSE.txt at 16.4.0 (read 2026-12-17) carries BSD-3-Clause (glslang proper), BSD-2-Clause, MIT, Apache-2.0 and GPL-3.0 with the Bison exception (for Bison files it says were removed long ago); compiles `src/video-ext/rgb_to_nv12.comp` to SPIR-V at build time and is linked into nothing, so none of them reaches a binary Iris-Slide ships (ARCHITECTURE D49) |
| vk-bootstrap | 1.4.363 (override, feature `open-gpu`) | — | vcpkg baseline (vcpkg's `ports/vk-bootstrap`: charles-lunarg/vk-bootstrap, tag v1.4.363, the archive's SHA-512 checked; read 2026-12-17); MIT (https://github.com/charles-lunarg/vk-bootstrap/blob/v1.4.363/LICENSE.txt); makes the open build's Vulkan device in `src/video-ext/` (ARCHITECTURE D49), loading no Vulkan library itself once handed volk's `vkGetInstanceProcAddr` |
| volk | 1.4.363.0 (override, feature `open-gpu`) | — | vcpkg baseline (vcpkg's `ports/volk`: zeux/volk, tag vulkan-sdk-1.4.363.0, the archive's SHA-512 checked; read 2026-12-17); MIT; loads the Vulkan loader at run time for `src/video-ext/`, so no target links it |
| VulkanMemoryAllocator | 3.4.0 (override) | v3.4.0 | vcpkg baseline |
| GLM | 1.0.3 (override) | 1.0.3 | vcpkg baseline |
| pybind11 | 3.1.0 (overlay: vcpkg's port without its python3 dependency) | v3.1.0 | vcpkg baseline; the archive's SHA-512 is vcpkg's |
| Catch2 | 3.15.1 (override, feature `tests`) | 3.15.1 | vcpkg `versions/c-/catch2.json` (baseline 3.16.0) |
| ONNX Runtime | 1.32.0 (overlay `ports/onnxruntime`, feature `onnxruntime`, with `IRIS_SLIDE_ONNX_RUNTIME`, on by default where Iris-Slide is the project built): Microsoft's NuGet package `Microsoft.ML.OnnxRuntime` 1.32.0, its prebuilt shared library for macOS arm64, Linux x64 and arm64 and Windows x64 and arm64, and its C and C++ headers, the archive's SHA-512 `7e3d8ff6ce68dace4cbf0c1d0e2085e1faf05d425e77580b875c1bd22802527a276ebbdfa07326005b5a8fd6ad8186c17e5710b44dc543acc6bffb3be45404b1` | — | https://api.nuget.org/v3-flatcontainer/microsoft.ml.onnxruntime/1.32.0/microsoft.ml.onnxruntime.1.32.0.nupkg; the SHA-512 equals the `packageHash` of NuGet's catalog entry (https://api.nuget.org/v3/catalog0/data/2026.11.13.10.13.14/microsoft.ml.onnxruntime.1.32.0.json, published 2026-11-13, read 2026-12-02); MIT (`licenses/ONNXRUNTIME_LICENSE`; the package's ThirdPartyNotices.txt is installed with the port's copyright); read_tile's cipher (ARCHITECTURE D46) and the encoder's opt-in check of a trained model (D39); a build with the option off carries none |
| Iris-Headers | `4d662609c04a4ad2608362329bb72dc0ded13fac` (the head of Iris-Headers' branch that pairs with this one: its encoder tuning, write order and API changes, which move the encoder's API into Iris-Slide, `include/IrisSlideEncode.hpp`, and leave the HTJ2K kernels to Iris-HTJ2K; moved 2026-12-15 from `6d8f54d`, whose code it keeps, changing comments and documents alone; that moved 2026-12-14 (EncoderApiHome_47.18) from `51e2919`, 2026-12-12 (CommandDefaults_45.34) from `ce9b5ee`, main's merge of Aptix-Bio/Iris-Headers#24, and moved to that branch's merge once it lands; `ce9b5ee` moved 2026-12-11 (PortMoved_46.2) from `7167100`, main's merge of #23, moved 2026-12-03 from its head `c465bba`) | — | `LayerExtent::zPlanes`; it carries `Result::where` an `Iris::Location` (#23), https://github.com/Aptix-Bio/Iris-Headers/commit/4d662609c04a4ad2608362329bb72dc0ded13fac, the archive's SHA-512 computed 2026-12-15 from GitHub's archive |
| Iris-HTJ2K | `36d2be0d11b97f1688131eac9eda3fb58f771b17` (overlay `ports/iris-htj2k`, features `iris-htj2k` and `iris-htj2k-gpu`, with `IRIS_SLIDE_USE_IRIS_HTJ2K`; main's merge of Aptix-Bio/Iris-HTJ2K#1; HtJ2kPort_47.16) | — | MIT; decodes HTJ2K source frames on the CPU through its Highway kernels, which the Decode_15 test holds to OpenJPEG, and, with its `gpu` feature, carries the GPU stages the open build's device runs (`src/video-ext/`, Decode_17; held to their CPU kernels by Decode_16 where `IRIS_SLIDE_GPU_TESTS` runs the tests that need a Vulkan driver) and a parent build's device runs; its package says which in `IrisHtj2k_GPU`; https://github.com/Aptix-Bio/Iris-HTJ2K/commit/36d2be0d11b97f1688131eac9eda3fb58f771b17, the archive's SHA-512 computed 2026-12-15 from GitHub's archive of that commit (moved 2026-12-15 from `018237e`, the branch's head, whose tree it keeps; that moved 2026-12-15 from `88be330`, which moved 2026-12-14 from `ef92942`, as the paired branch's head moved). The `gpu` feature, chosen where the video extension or a parent build's device runs the stages, compiles the stages with Slang's compiler, `slangc`, at the release Iris-HTJ2K pins, 2025.17.2 (`IRIS_HTJ2K_DEP_SLANG`, its `cmake/dependencies.cmake`): the port downloads the host's archive from Slang's GitHub release (Windows x64, macOS arm64, Linux x64 and arm64), checks its SHA-512 and hands its `slangc` to Iris-HTJ2K's build, which refuses any other version (each archive's SHA-256 equals Iris-HTJ2K's pin and GitHub's digest; the SHA-512s computed 2026-12-16 from the same downloads). The triplets still pass `VULKAN_SDK` to the port untracked, which nothing reads now; it leaves with the next change to the triplets, since a triplet's change rebuilds every package. The `ci` preset decodes with Iris-HTJ2K on the CPU (`IRIS_SLIDE_USE_IRIS_HTJ2K` ON); with `IRIS_SLIDE_OPEN_GPU` on by default, every cell that builds the encoder chooses the `gpu` feature and compiles the stages with the port's `slangc`. The preset turns the GPU tests off (`IRIS_SLIDE_GPU_TESTS` OFF), since the runners have no GPU: every CI cell runs `decode_golden_htj2k_frames`, and no CI cell runs a `[Decode_16]` case |
| Iris-File-Extension | `92d579b93ba9a0659558b90b344571a742b09f4f` (main's merge of Aptix-Bio/Iris-File-Extension#23: the Builder reserves the file summary after the header and fills it at `finalize`, which takes `append_cipher`'s placement for the cipher run; moved 2026-12-07 (SummaryAdopted_20.8) from `bb2880f`, main's merge of #22, which moved IFE's design notes into `development/` and changed comments alone in its library sources, its specification and generator unchanged; that moved 2026-12-04 from `287886f`, main's merge of #21, the codec cipher made its entries array, as IFE's main holds it after its history was rewritten on 2026-12-03, its library sources, specification and tests the same as the merge first pinned, `349eb0f`; before that, on 2026-12-03, from `ad8dd0f`, then from `060a6a6`, `7030499`, `c86205f`, `f165720` and `a9f99d4`, #20's heads, and `d4ac2d6`, #20's merge) | — | the 1.1 file summary after the header, reserved and filled by the Builder (#23), and the 1.1 codec cipher, an array of slotted entries, read by the Parser's `cipher_entry` and written by `append_cipher`, which returns a `Result` and the run's placement, the codebook's MULTIPLIER (R-10.20.26), with the entropy tables read through a lens over the block, and the codebook and lane rules its reader enforces; it carries main's merges of #17 to #23, https://github.com/Aptix-Bio/Iris-File-Extension/commit/92d579b93ba9a0659558b90b344571a742b09f4f, the archive's SHA-512 computed 2026-12-07 (SummaryAdopted_20.8) |
| Emscripten SDK | 6.0.13, `35659964bc2762fffec0d257997fb61475f765b7` | — | https://github.com/emscripten-core/emsdk/releases/tag/6.0.13 |
| sccache | v0.19.0 | — | through mozilla-actions/sccache-action v0.0.11 |
| CPython (CI's `python` cell) | 3.14.6 | — | through actions/setup-python v7.1.0, `6d4fd22b20465ccc0f7354476588e8df7c9ca0e0`; PSF-2.0 |
| numpy, pybind11-stubgen (CI's `python` cell) | 2.5.5, 3.0.0 | — | PyPI, `python/requirements-ci.txt`, every published file's SHA-256, installed with `--require-hashes`; BSD-3-Clause |

## Building locally

`cmake --workflow --preset release` (or `cmake --preset release` and
`cmake --build --preset release`) fetches vcpkg into `dependencies/`, builds the
packages once into `dependencies/vcpkg-archives`, and restores them in every
later build folder. vcpkg needs `pkg-config` on macOS and Linux (Homebrew's
`pkgconf`, or `PKG_CONFIG` naming one). The JavaScript module is
`cmake --workflow --preset wasm` in `javascript/`, which also fetches the
Emscripten SDK and runs the rANS coder's tests, built for wasm32, under the SDK's Node
(CoderInWasm_36.5); CI's `javascript` job runs the same test preset. `-DIRIS_SYSTEM_DEPENDENCIES=ON` skips vcpkg and finds the same
packages installed on the system.
Added to a parent project as a subdirectory after that project has made
Iris-Headers and IFE (rule 4's exception, D31), Iris-Slide takes the parent's
`Iris::IrisHeaders` and `IrisFileExtensionStatic` and still finds its third-party
libraries through vcpkg.json.

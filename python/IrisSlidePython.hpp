/**
 * @file IrisSlidePython.hpp
 * @author Ryan Landvater
 * @brief  Iris Slide API Python Bindings.
 * @version 2025.1.0
 * @date 2025-01-14
 *
 * @copyright Copyright (c) 2025
 * Created by Ryan Landvater on 1/14/2025
 *
 */
#include "IrisSlidePriv.hpp"
#include "IrisSlideRemote.hpp"
#include "IrisSlideCipherAppend.hpp"
#include <algorithm>
#include <chrono>
#include <exception>
#include <iomanip>
#include <thread>
namespace IrisSlide {
Version _get_codec_version ()
{
    return Version {
        IRIS_SLIDE_MAJOR_VERSION,
        IRIS_SLIDE_MINOR_VERSION,
        IRIS_SLIDE_BUILD_NUMBER
    };
}
inline Result _validate_slide  (const std::string& file_path)
{
    return validate_slide ( SlideOpenInfo {
        .filePath       = file_path,
        .context        = nullptr,
        .writeAccess    = false
    });
}
inline Slide _open_slide (const std::string& file_path, const Context& context = nullptr, const bool write_access = false)
{
    Slide slide = open_slide ( SlideOpenInfo {
        .filePath       = file_path,
        .context        = context,
        .writeAccess    = write_access
    });
    return slide;
}
inline std::tuple<Result, SlideInfo> _get_info (const Slide& slide)
{
    SlideInfo info;
    return std::tuple<Result,SlideInfo>
        (get_slide_info(slide, info),info);
}
struct SlideTile {
    Buffer          data;
};
// RTM Api_04, Bindings_01
/// A failed Result raised as RuntimeError with its message.
inline void raise_if_failed (const Iris::Result& result)
{
    if (result.failed()) throw std::runtime_error(result.message);
}
inline TileReadDesc tile_read_desc (const Slide& slide, unsigned layer, unsigned tile, std::optional<std::uint16_t> z_plane,
                                    TileCorrection correction = TileCorrection::CIPHER)
{
    return {.slide = slide, .layer = layer, .tile = tile, .z_plane = z_plane.value_or(Z_PLANE_SHOWN), .correction = correction};
}
// RTM Phantom_04, Phantom_05
/// A FetchRequest as Python holds it: the range to read, where it goes in the slide's cache (the
/// object's own buffer, so a memoryview of it keeps it, and through it the cache, alive), and
/// complete(), its completion. A request dropped uncompleted is asked for again.
struct PythonFetchRequest {
    FetchRequest   request;
    detail::RemoteSlide remote;   ///< the cache the destination lies in, kept while Python holds the request
    py::buffer_info buffer ()
    {
        return py::buffer_info(request.destination.data(), sizeof(std::uint8_t), py::format_descriptor<std::uint8_t>::format(), 1,
                               {static_cast<py::ssize_t>(request.destination.size())}, {static_cast<py::ssize_t>(sizeof(std::uint8_t))},
                               false);
    }
    /// Completes the request: with no error once its bytes are written, with the network function's
    /// error otherwise. Raises RuntimeError with what the check of the bytes refused, the error itself included.
    void complete (const std::optional<std::string>& error)
    {
        const Iris::Result fetched = error ? codec_failure(SlideError::REMOTE_FETCH_FAILED, *error) : Iris::Result::success();
        raise_if_failed(request.complete(fetched));
    }
    // RTM Phantom_09
    /// Says the first @p received bytes of destination are written: each tile whose bytes all lie within
    /// them is readable now. The interpreter lock is released while they are checked, so the reading
    /// thread pays for that alone. Raises RuntimeError with what the check refused.
    void on_received (Iris::File::Size received)
    {
        Iris::Result checked;
        {
            const py::gil_scoped_release released;
            checked = request.complete.on_received(received);
        }
        raise_if_failed(checked);
    }
};
/// Takes @p remote's next request and calls @p network_fn with it, the interpreter lock held; whether
/// it was called. An exception network_fn raises cannot cross the library's noexcept call, so it is
/// raised here, and the request, dropped, is asked for again.
inline bool hand_next (const detail::RemoteSlide& remote, const py::function& network_fn)
{
    FetchRequest request;
    raise_if_failed(detail::next_fetch(remote, request));
    if (!request.complete) return false;
    network_fn(PythonFetchRequest {.request = std::move(request), .remote = remote});
    return true;
}
// RTM Phantom_04
/// fetch_tiles with a Python callable taking a FetchRequest: whether it was called; false for a slide
/// opened from a local file.
inline bool _fetch_tiles (const Slide& slide, const py::function& network_fn)
{
    detail::RemoteSlide remote;
    raise_if_failed(detail::remote_of(slide, remote));
    return remote && hand_next(remote, network_fn);
}
/// The remote tiles a library callback hands over, kept as (layer, tile) tuples for a Python callable. The
/// callback cannot throw, so a failed allocation is kept as `lost` and raised once the library's call returns.
struct TilePairs
{
    std::vector<std::pair<std::uint32_t, std::uint32_t>> pairs;
    bool lost = false;
    /// The library's callback: it stores the tiles it is given.
    auto keeper () noexcept
    {
        return [this](std::span<const RemoteTile> tiles) noexcept {
            try {
                pairs.assign(tiles.size(), {});
                std::ranges::transform(tiles, pairs.begin(), [](const RemoteTile& tile) { return std::pair {tile.layer, tile.tile}; });
            } catch (const std::bad_alloc&) {
                lost = true;   // raised by hand_to, since the callback cannot throw
            }
        };
    }
    /// Raises MemoryError for tiles that could not be kept, then calls @p callable with them, once, if there are any.
    void hand_to (const py::function& callable) const
    {
        if (lost) throw std::bad_alloc();
        if (!pairs.empty()) callable(pairs);
    }
};
// RTM Phantom_09
/// drain_on_received_callbacks with a Python callable taking a list of (layer, tile) tuples, called on
/// this thread once with every tile that arrived since the last drain, and not at all when none has.
inline void _drain_on_received_callbacks (const Slide& slide, const py::function& on_tiles_received)
{
    TilePairs arrived;
    raise_if_failed(drain_on_received_callbacks(slide, arrived.keeper()));
    arrived.hand_to(on_tiles_received);
}
// RTM Phantom_10
/// want_tiles with the caller's wanted tiles as (layer, tile) tuples and a Python callable taking a list of
/// (layer, tile) tuples, called on this thread once with every tile let go since the last call, and not at
/// all when none was.
inline void _want_tiles (const Slide& slide, const std::vector<std::pair<std::uint32_t, std::uint32_t>>& wanted,
                         const py::function& on_released)
{
    std::vector<RemoteTile> tiles(wanted.size());
    std::ranges::transform(wanted, tiles.begin(), [](const auto& tile) { return RemoteTile {.layer = tile.first, .tile = tile.second}; });
    TilePairs released;
    raise_if_failed(want_tiles(slide, tiles, released.keeper()));
    released.hand_to(on_released);
}
// RTM Phantom_06
/// The caches open_remote_slide opened through Iris.remote, with no network function of the caller's:
/// only their slides' reads wait. Kept by the binding, since the Slide keeps no network function, and
/// read and written with the interpreter lock held, which orders them; an entry whose slide is gone is
/// pruned as another is added.
inline std::vector<std::weak_ptr<RemoteSlide_t>>& served_by_module ()
{
    static std::vector<std::weak_ptr<RemoteSlide_t>> served;
    return served;
}
/// A slide opened with open_remote_slide and no network function of the caller's reads as a local one
/// (decided 2026-12-07): each read waits for its tile, fetching through Iris.remote, the binding's
/// network function, on the reading thread. A slide given the caller's own network function is the
/// caller's to fetch for, whatever its source, and its reads return what the C++ library's do:
/// resident False for a tile not yet arrived.
inline bool fetch_remote (const Slide& slide)
{
    return _fetch_tiles(slide, py::module_::import("Iris.remote").attr("fetch").cast<py::function>());
}
/// How often a read waiting on a fetch another thread has in flight looks again, and for how long.
constexpr auto REMOTE_POLL     = std::chrono::milliseconds(2);
constexpr auto REMOTE_PATIENCE = std::chrono::seconds(120);
/// Returns once the tile @p layer, @p tile of @p slide is resident: at once for a local slide and for
/// a remote one the caller fetches for; for one Iris.remote serves, after fetching what the slide wants
/// on this thread, and while another thread's fetch holds the tile, looking again every REMOTE_POLL
/// with the interpreter lock released.
inline void wait_resident (const Slide& slide, unsigned layer, unsigned tile)
{
    detail::RemoteSlide remote;
    raise_if_failed(detail::remote_of(slide, remote));
    if (!remote || std::ranges::none_of(served_by_module(), [&remote](const std::weak_ptr<RemoteSlide_t>& served) {
            return served.lock() == remote;
        })) return;
    const auto deadline = std::chrono::steady_clock::now() + REMOTE_PATIENCE;
    TileReadInfo info;
    raise_if_failed(get_tile_read_info({.slide = slide, .layer = layer, .tile = tile}, info));
    while (!info.resident) {
        if (std::chrono::steady_clock::now() > deadline) throw std::runtime_error
            ("layer " + std::to_string(layer) + ", tile " + std::to_string(tile) + " of the remote slide did not arrive within " +
             std::to_string(REMOTE_PATIENCE.count()) + " seconds");
        const bool requested = fetch_remote(slide);
        if (!requested) {
            const py::gil_scoped_release released;
            std::this_thread::sleep_for(REMOTE_POLL);
        }
        raise_if_failed(get_tile_read_info({.slide = slide, .layer = layer, .tile = tile}, info));
    }
}
/// The request size request_least and request_most name: both fix it and neither sizes it from the link
/// (RemoteSlideDesc::request_size); one alone names no request size, so it is refused naming the one given.
inline std::optional<RequestBytes> request_of (std::optional<Iris::File::Size> request_least, std::optional<Iris::File::Size> request_most)
{
    if (request_least.has_value() != request_most.has_value()) throw std::invalid_argument
        ("a fixed request size takes both request_least and request_most, and a request size taken from the link neither; only " +
         std::string(request_least ? "request_least" : "request_most") + " was given");
    if (!request_least || !request_most) return std::nullopt;
    return RequestBytes {.least = *request_least, .most = *request_most};
}
// RTM Phantom_01
/// open_remote_slide: the remote file source through network_fn, or through Iris.remote, the binding's
/// HTTP network function, when none is given; the file's size comes from its header, in the first request.
/// The opening requests are handed out with the interpreter lock held and waited for with it released,
/// as the C++ call does, so a network function completing on another Python thread can run meanwhile.
inline Slide _open_remote_slide (const std::string& source, const Context& context, std::optional<Iris::File::Size> request_least,
                                 std::optional<Iris::File::Size> request_most, Iris::File::Size capacity,
                                 bool keep_retrieved_tile_indices, const std::optional<py::function>& network_fn)
{
    // The arguments are checked before the host is asked anything.
    const std::optional<RequestBytes> request_size = request_of(request_least, request_most);
    const py::module_ remote_module = py::module_::import("Iris.remote");
    const bool served = remote_module.attr("serves")(source).cast<bool>();
    if (!network_fn && !served) throw std::invalid_argument
        (shown_source(source) + " is not an HTTP or HTTPS URL, which open_remote_slide reads without a network_fn");   // RTM Phantom_11
    const py::function network = network_fn ? *network_fn : remote_module.attr("fetch").cast<py::function>();
    detail::RemoteSlide remote;
    raise_if_failed(detail::create_remote_slide({.context = context, .source = source, .request_size = request_size,
                                           .capacity = capacity, .keep_retrieved_tile_indices = keep_retrieved_tile_indices}, remote));
    Slide slide;
    while (!slide) {
        static_cast<void>(hand_next(remote, network));
        Iris::Result waited;
        {
            const py::gil_scoped_release released;
            waited = detail::await_opening(remote, slide);
        }
        raise_if_failed(waited);
    }
    if (!network_fn) {
        std::erase_if(served_by_module(), [](const std::weak_ptr<RemoteSlide_t>& served) { return served.expired(); });
        served_by_module().push_back(remote);
    }
    return slide;
}inline TileReadInfo _get_tile_read_info (const Slide& slide, unsigned layer, unsigned tile, std::optional<std::uint16_t> z_plane,
                                         TileCorrection correction = TileCorrection::CIPHER)
{
    wait_resident(slide, layer, tile);
    TileReadInfo info;
    raise_if_failed(get_tile_read_info(tile_read_desc(slide, layer, tile, z_plane, correction), info));
    return info;
}
/// The tile as a [length, length, 4] RGBA array, and what the read wrote; a tile that is not encoded
/// (NULL_TILE) gives an empty array. The interpreter lock is released while the tile decodes.
inline std::pair<py::array_t<uint8_t>, TileReadInfo> _read_tile (const Slide& slide, unsigned layer, unsigned tile,
                                                                std::optional<std::uint16_t> z_plane,
                                                                TileCorrection correction = TileCorrection::CIPHER)
{
    const TileReadDesc desc = tile_read_desc(slide, layer, tile, z_plane, correction);
    TileReadInfo info = _get_tile_read_info(slide, layer, tile, z_plane, correction);
    if (!info.z_planes) return {py::array_t<uint8_t>(), info};
    auto array  = py::array_t<uint8_t>(std::vector<size_t>{info.length, info.length, RGBA_BYTES});
    auto pixels = Iris::Wrap_weak_buffer_fom_data(array.mutable_data(0), array.size());
    Iris::Result read;
    {
        const py::gil_scoped_release released;
        read = read_tile(desc, pixels, info);
    }
    raise_if_failed(read);
    return {array, info};
}
// RTM Api_07
/// The tile's stream as the file stores it, as bytes, and what get_tile says of it; a tile that is
/// not encoded gives empty bytes. The bytes are a copy and the info's weak stream is dropped, since a
/// Python object can outlive the slide's mapping the stream lies in.
inline std::pair<py::bytes, TileGetInfo> _get_tile (const Slide& slide, unsigned layer, unsigned tile)
{
    wait_resident(slide, layer, tile);
    TileGetInfo info;
    raise_if_failed(get_tile({.slide = slide, .layer = layer, .tile = tile}, info));
    const py::bytes stream = info.stream ? py::bytes(static_cast<const char*>(info.stream->data()), info.bytes) : py::bytes();
    info.stream = nullptr;
    return {stream, info};
}
// RTM Phantom_06
/// read_tile given a callback (decided 2026-12-07): the read runs on Iris.remote's thread pool and
/// returns at once, and callback(future) follows it, future.result() the pixels and info or raising
/// what the read raised. async_read_tile is the same call with the callback first, for a caller who
/// looks for it by that name.
inline void _read_tile_then (const Slide& slide, unsigned layer, unsigned tile, std::optional<std::uint16_t> z_plane,
                             TileCorrection correction, const py::function& callback)
{
    const py::cpp_function read([slide, layer, tile, z_plane, correction]() { return _read_tile(slide, layer, tile, z_plane, correction); });
    py::module_::import("Iris.remote").attr("submit")(read, callback);
}
inline void _async_read_tile (const Slide& slide, unsigned layer, unsigned tile, const py::function& callback,
                              std::optional<std::uint16_t> z_plane, TileCorrection correction)
{
    _read_tile_then(slide, layer, tile, z_plane, correction, callback);
}
// RTM Api_09
/// A default CipherAppendDesc, so Python's keyword defaults are the core's and are written once.
const CipherAppendDesc CIPHER_APPEND_DEFAULTS;
using TileIndicesArray = py::array_t<std::uint16_t, py::array::c_style | py::array::forcecast>;
/// append_cipher with CipherAppendDesc's fields as arguments: the model and the codebook as bytes,
/// each tile's indices as a uint16 array (an empty one omits the tile's stream). The interpreter lock
/// is released while the slide is written; a failed Result is raised as RuntimeError with its message.
inline CipherAppendInfo _append_cipher (const std::string& slide, std::uint32_t layer_start, std::uint32_t layer_count,
                                        const py::bytes& model, Iris::File::constants::ModelContracts model_contract,
                                        Iris::File::constants::CodebookRoles codebook_role, std::uint32_t codebook_entries,
                                        std::uint16_t codebook_values, Iris::File::constants::CodebookDtypes codebook_dtype,
                                        float codebook_multiplier, const py::bytes& codebook,
                                        const std::vector<TileIndicesArray>& tile_indices, std::uint8_t lanes)
{
    const std::string_view model_bytes = model, codebook_bytes = codebook;
    std::vector<std::span<const std::uint16_t>> tiles;
    tiles.reserve(tile_indices.size());
    for (const TileIndicesArray& indices : tile_indices) tiles.emplace_back(indices.data(), static_cast<std::size_t>(indices.size()));
    const CipherAppendDesc desc {
        .slide    = slide,
        .layers   = {.start = layer_start, .number = layer_count},
        .model    = {.contract = model_contract,
                     .serialized = Iris::Wrap_weak_buffer_fom_data(model_bytes.data(), model_bytes.size())},
        .codebook = {.role = codebook_role, .entries = codebook_entries, .values = codebook_values, .dtype = codebook_dtype,
                     .multiplier = codebook_multiplier,
                     .stored = codebook_bytes.empty() ? nullptr
                                                      : Iris::Wrap_weak_buffer_fom_data(codebook_bytes.data(), codebook_bytes.size())},
        .tile_indices = tiles,
        .lanes    = lanes};
    CipherAppendInfo info;
    Iris::Result appended;
    {
        const py::gil_scoped_release released;
        appended = append_cipher(desc, info);
    }
    raise_if_failed(appended);
    return info;
}
// RTM Api_08
/// What get_cipher hands back for a layer, with append_cipher's argument names: the slots as bytes,
/// copied, since a Python object can outlive the slide's mapping the weak buffers lie in.
struct CipherReadInfo {
    std::uint32_t                         layer_start      = 0;
    std::uint32_t                         layer_count      = 0;   ///< 0 when no entry serves the layer
    Iris::File::constants::ModelContracts model_contract      = Iris::File::constants::ModelContracts::MODEL_CONTRACT_UNDEFINED;
    py::bytes                             model;
    Iris::File::constants::CodebookRoles  codebook_role       = Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_UNDEFINED;
    std::uint32_t                         codebook_entries    = 0;
    std::uint16_t                         codebook_values     = 0;
    Iris::File::constants::CodebookDtypes codebook_dtype      = Iris::File::constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED;
    float                                 codebook_multiplier = 0.f;
    py::bytes                             codebook;
    Iris::File::constants::CipherStreams  tile_streams        = Iris::File::constants::CipherStreams::CIPHER_STREAM_UNDEFINED;
    std::string                           model_refusal;
};
/// The bytes of @p buffer, copied; empty bytes for none.
inline py::bytes copied (const Iris::Buffer& buffer)
{
    return buffer ? py::bytes(static_cast<const char*>(buffer->data()), buffer->size()) : py::bytes();
}
/// get_cipher for @p layer; a failed Result is raised as RuntimeError with its message.
inline CipherReadInfo _get_cipher (const Slide& slide, std::uint32_t layer)
{
    CipherGetInfo got;
    raise_if_failed(get_cipher({.slide = slide, .layer = layer}, got));
    return {.layer_start = got.layers.start, .layer_count = got.layers.number,
            .model_contract = got.model.contract, .model = copied(got.model.serialized),
            .codebook_role = got.codebook.role, .codebook_entries = got.codebook.entries,
            .codebook_values = got.codebook.values, .codebook_dtype = got.codebook.dtype,
            .codebook_multiplier = got.codebook.multiplier, .codebook = copied(got.codebook.stored),
            .tile_streams = got.tile_streams, .model_refusal = std::string(got.model_refusal)};
}
// RTM Api_10
/// What get_clinical_stream hands back, the stream as bytes, copied, since a Python object can outlive
/// the slide's mapping the weak buffer lies in.
struct ClinicalReadInfo {
    Iris::File::constants::ClinicalEncodings encoding = Iris::File::constants::ClinicalEncodings::CLINICAL_UNDEFINED;
    py::bytes                                stream;
};
/// get_clinical_stream; a failed Result is raised as RuntimeError with its message.
inline ClinicalReadInfo _get_clinical_stream (const Slide& slide)
{
    ClinicalStreamInfo got;
    raise_if_failed(get_clinical_stream(slide, got));
    return {.encoding = got.encoding, .stream = copied(got.stream)};
}
// RTM Api_08
/// The tile's VQ indices as a [length / 4, length / 4] uint16 array, row-major over its 4 x 4 cells,
/// and what read_tile_indices says of them; a tile with none reads as entry 0 throughout.
inline std::pair<py::array_t<std::uint16_t>, TileIndicesInfo> _read_tile_indices (const Slide& slide, std::uint32_t layer,
                                                                                  std::uint32_t tile)
{
    const TileReadInfo read = _get_tile_read_info(slide, layer, tile, std::nullopt);
    const std::size_t side = read.length / Cipher::CELL_SIDE;
    auto array = py::array_t<std::uint16_t>(std::vector<std::size_t>{side, side});
    TileIndicesInfo info;
    Iris::Result indices;
    {
        const py::gil_scoped_release released;
        indices = read_tile_indices({.slide = slide, .layer = layer, .tile = tile},
                                    std::span(array.mutable_data(), static_cast<std::size_t>(array.size())), info);
    }
    raise_if_failed(indices);
    return {array, info};
}
inline py::array_t<uint8_t> _read_slide_tile (const Slide& __sl, const unsigned __li, const unsigned __ti)
{
    return _read_tile(__sl, __li, __ti, std::nullopt).first;
}
inline py::array_t<uint8_t> _read_slide_tile_coords (const Slide& __sl, const unsigned __li, const unsigned __xi, const unsigned __yi)
{
    const auto extent = __sl->get_slide_info().extent;
    if (__li >= extent.layers.size()) throw std::runtime_error
        ("layer " + std::to_string(__li) + " is outside the slide's " + std::to_string(extent.layers.size()) + " layers");
    const auto& layer = extent.layers[__li];
    if (__xi >= layer.xTiles || __yi >= layer.yTiles) throw std::runtime_error
        ("tile (" + std::to_string(__xi) + ", " + std::to_string(__yi) + ") is outside layer " + std::to_string(__li) + "'s " +
         std::to_string(layer.xTiles) + " x " + std::to_string(layer.yTiles) + " tiles");
    return _read_slide_tile(__sl, __li, __yi * layer.xTiles + __xi);
}
/// The tile's red, green and blue as a [3, length, length] array.
inline py::array_t<uint8_t> _read_slide_tile_channels (const Slide& __sl, const unsigned __li, const unsigned __ti)
{
    const auto [rgba, info] = _read_tile(__sl, __li, __ti, std::nullopt);
    if (!info.z_planes) return rgba;
    auto array = py::array_t<uint8_t>(std::vector<size_t>{RGB_BYTES, info.length, info.length});
    const uint8_t* from = rgba.data(0);
    uint8_t* to = array.mutable_data(0);
    const size_t pixels = size_t(info.length) * info.length;
    for (size_t c = 0; c < RGB_BYTES; ++c)
        for (size_t i = 0; i < pixels; ++i) to[c * pixels + i] = from[i * RGBA_BYTES + c];
    return array;
}
inline std::tuple<Result,AssociatedImageInfo> _get_associated_image_info (const Slide& __sl, const std::string& label)
{
    AssociatedImageInfo info {
        .imageLabel = label
    };
    return std::tuple<Result,AssociatedImageInfo>
    (get_associated_image_info(__sl, info),info);
}
inline py::array_t<uint8_t> _read_associated_image (const Slide& __sl, const std::string& label)
{
    // Get the info for shaping
    AssociatedImageInfo info {
        .imageLabel = label
    };
    auto result = get_associated_image_info(__sl, info);
    if (result.failed())
        return py::array_t<uint8_t>();
    
    auto shape  = std::vector<size_t>{info.height,info.width,4};
    auto array  = py::array_t<uint8_t>(shape);
    auto buffer = Iris::Wrap_weak_buffer_fom_data(array.data(0), array.size());
    
    // Read the actual image bytes
    auto pixels = read_associated_image({
        .slide                  = __sl,
        .imageLabel             = label,
        .optionalDestination    = buffer,
        .desiredFormat          = Iris::FORMAT_R8G8B8A8
    });
    if (!buffer) return py::array_t<uint8_t>();
    if (buffer != pixels) {
        printf("Failed to read slide pixel values into destination buffer; buffer was insuffiently sized");
        return py::array_t<uint8_t>();
    }
    return array;
}
inline std::string PRINT_ENCODING (Encoding encoding)
{
    switch (encoding) {
        case TILE_ENCODING_UNDEFINED:   return "Slide Tile Encoding: Undefined encoding\n";
        case TILE_ENCODING_IRIS:        return "Slide Tile Encoding: Iris Slide Encoded\n";
        case TILE_ENCODING_JPEG:        return "Slide Tile Encoding: Jpeg Encoded\n";
        case TILE_ENCODING_AV1:         return "Slide Tile Encoding: AV1 Encoded\n";
    }
    // A value Encoding does not declare, 4 and 5 among them (undefined, as IFE defines every value its
    // tile_encodings does not list), is described by its value.
    return "Slide Tile Encoding: tile encoding " + std::to_string(int(encoding)) + ", which Iris Slide does not read\n";
}
inline std::string PRINT_METADATA_TYPE (MetadataType type)
{
    std::stringstream descr;
    descr << "Metadata Type: ";
    switch (type) {
        case METADATA_UNDEFINED:
            descr << "Undefined";
            break;
        case METADATA_I2S:
            descr << "I2S";
            break;
        case METADATA_DICOM:
            descr << "DICOM";
            break;
        case METADATA_FREE_TEXT:
            descr << "Free text";
            break;
    }
    return descr.str();
}
inline std::string _read_attribute (const Attributes& attributes, const std::string& key)
{
    auto value = attributes.find(key);
    if (value == attributes.cend())
        return "No value returned for attribute " + key + "\n";
    return std::string(value->second.begin(),value->second.end());
}
inline std::string PRINT_ATTRIBUTE_LIST (const Attributes& attributes)
{
    std::stringstream descr;
    descr   << "Slide attributes:\n";
    descr   << "Attributes type: " << PRINT_METADATA_TYPE(attributes.type) << "\n";
    descr   << "Attributes version: " << attributes.version << "\n";
    switch (attributes.type) {
    case METADATA_I2S:
    for (auto&& attr : attributes)
        descr   << "\t" << attr.first << ": "
                << std::string(attr.second.begin(),attr.second.end())
                << "\n";
        break;
    case METADATA_DICOM:
    for (auto&& attr : attributes) try {
        unsigned int tag = std::stoul(attr.first);
        unsigned int group = (tag >> 16) & 0xFFFF;
        unsigned int element = tag & 0xFFFF;
        descr   << "\t(" << std::hex << std::uppercase << std::setfill('0')
                << std::setw(4) << group << ","
                << std::setw(4) << element << ")" << std::dec << ": ";
        descr   << std::string(attr.second.begin(),attr.second.end())
                << "\n";
    } catch (...) {
        descr   << "\t" << attr.first << ": "
                << std::string(attr.second.begin(),attr.second.end())
                << "\n";
    }
    default:
        break;
    }
    return descr.str();
}
inline std::string PRINT_ASSOCIATED_IMAGE_LIST (const Metadata::ImageLabels& labels)
{
    std::stringstream descr;
    for (auto&& label : labels)
        descr << label << "\n";
    return descr.str();
}
inline std::string PRINT_METADATA (const Metadata metadata)
{
    std::stringstream descr;
    descr   << "File Metadata Description:\n"
            << "\tEncoded with Iris Slide Version: "
                << metadata.codec.major << "."
                << metadata.codec.minor << "."
                << metadata.codec.build  << "\n";

    descr   << "Attributes:\n"
            << PRINT_ATTRIBUTE_LIST(metadata.attributes);
    
    descr   << "Associated Images:\n";
    for (auto&& label : metadata.associatedImages)
        descr   << "\t" << label << "\n";
    
    descr   << "Magnification Coefficient: "
            << metadata.magnification << "/scale\n";
    
    descr   << "Normalized microns per pixel: "
            << metadata.micronsPerPixel << "um/pix/scale\n";
    
    return descr.str();
}
inline std::string PRINT_SLIDE_INFO (const SlideInfo& info)
{
    return
    PRINT_ENCODING(info.encoding) +
    PRINT_EXTENT(info.extent) +
    PRINT_METADATA(info.metadata);
}
} // END IRISSLIDE NAMESPACE


static inline void DEFINE_IRIS_SLIDE_SUBMODULE (pybind11::module_& base)
{
    using namespace Iris;
    using namespace IrisSlide;
    using namespace pybind11::literals;
    
    auto m = base.def_submodule("Slide", "This is the Slide submodule that allows access to Iris Encoded Slide Files");
    
    // CLASS DEFINITIONS
    py::enum_<Encoding>                                     (m, "Encoding")
        .value("TILE_ENCODING_UNDEFINED",   TILE_ENCODING_UNDEFINED)
        .value("TILE_ENCODING_JPEG",        TILE_ENCODING_JPEG)
        .value("TILE_ENCODING_AV1",         TILE_ENCODING_AV1)
        .value("TILE_ENCODING_IRIS",        TILE_ENCODING_IRIS)
        .value("TILE_ENCODING_DEFAULT",     TILE_ENCODING_DEFAULT)
        .def("__repr__",                    &PRINT_ENCODING);

    py::enum_<MetadataType>                                 (m, "MetadataType")
        .value("METADATA_UNDEFINED",        METADATA_UNDEFINED)
        .value("METADATA_I2S",              METADATA_I2S)
        .value("METADATA_DICOM",            METADATA_DICOM)
        .value("METADATA_FREE_TEXT",        METADATA_FREE_TEXT)
        .def("__repr__",                    &PRINT_METADATA_TYPE);

    py::class_<Attributes>                                  (m, "Attributes")
        .def_readonly("type",               &Attributes::type)
        .def_readonly("version",            &Attributes::version)
        .def("__getitem__",                 &_read_attribute,
             py::arg("key"), "Return the slide attribute value associated with the provided key/token")
        .def("__repr__",                    &PRINT_ATTRIBUTE_LIST)
        .def("__len__", [](const Attributes &attr){
            return attr.size();
        })
        .def("__iter__", [](const Attributes &attr){
            return py::make_key_iterator(attr.begin(), attr.end());
        }, py::keep_alive<0, 1>())
        .def("__contains__", [](const Attributes &attr,
                                const std::string &key){
            return attr.find(key)==attr.cend()?false:true;
        });
    
    py::class_<Metadata>                                    (m, "Metadata")
        .def_readonly("codec_version",      &Metadata::codec)
        .def_readonly("attributes",         &Metadata::attributes)
        .def_readonly("associated_images",  &Metadata::associatedImages)
        // RTM Bindings_01: a profile is binary (ICC.1), so it is bytes; text would fail to decode it.
        .def_property_readonly("icc_profile", [](const Metadata& metadata) { return py::bytes(metadata.ICC_profile); },
             "The slide's ICC colour profile as bytes, copied; empty for none")
        .def_readonly("annotations",        &Metadata::annotations)
        .def_readonly("annotation_groups",  &Metadata::annotationGroups)
        .def_readonly("microns_per_pixel",  &Metadata::micronsPerPixel)
        .def_readonly("magnification",      &Metadata::magnification)
        .def("__repr__",                    &PRINT_METADATA)
        .doc()="Slide metadata containing information about the Iris File Extension slide file";
    
    py::class_<SlideInfo>                                   (m, "SlideInfo")
        .def_readonly("extent",             &SlideInfo::extent)
        .def_readonly("encoding",           &SlideInfo::encoding)
        .def_readonly("metadata",           &SlideInfo::metadata)
        .def("__repr__",                    &PRINT_SLIDE_INFO)
        .doc() = "Basic slide information that includes the version of Iris Slide used to encode the slide file, the slide extent, in pixels at the highest-resolution layer, and the layers comprising number of 256 pixel tiles";
    
    py::enum_<ImageEncoding>                                (m, "AssociatedImageEncoding")
        .value("IMAGE_ENCODING_UNDEFINED",  IMAGE_ENCODING_UNDEFINED)
        .value("IMAGE_ENCODING_PNG",        IMAGE_ENCODING_PNG)
        .value("IMAGE_ENCODING_JPEG",       IMAGE_ENCODING_JPEG)
        .value("IMAGE_ENCODING_AVIF",       IMAGE_ENCODING_AVIF)
        .value("IMAGE_ENCODING_DEFAULT",    IMAGE_ENCODING_DEFAULT);
    
    py::class_<AssociatedImageInfo>                         (m, "AssociatedImageInfo")
        .def_readonly("image_label",        &AssociatedImageInfo::imageLabel)
        .def_readonly("width",              &AssociatedImageInfo::width)
        .def_readonly("height",             &AssociatedImageInfo::height)
        .def_readonly("encoding",           &AssociatedImageInfo::encoding)
        .def_readonly("source_format",      &AssociatedImageInfo::sourceFormat);
//        .def_readonly("orientation",        &AssociatedImageInfo::orientation);
    
    // RTM Api_04, Api_08
    py::enum_<TileCorrection>                               (m, "TileCorrection")
        .value("CIPHER",                    TileCorrection::CIPHER)
        .value("DECODED",                   TileCorrection::DECODED);

    py::class_<TileReadInfo>                                (m, "TileReadInfo")
        .def_readonly("length",             &TileReadInfo::length,       "The tile length: pixels across and down")
        .def_readonly("bytes",              &TileReadInfo::bytes,        "The bytes of the pixels; 0 for a tile that is not encoded")
        .def_readonly("format",             &TileReadInfo::format,       "The pixels' layout")
        .def_readonly("encoding",           &TileReadInfo::encoding,     "The tile byte-stream's encoding")
        .def_readonly("z_plane",            &TileReadInfo::z_plane,      "The focal plane read (asked for, for a tile not encoded)")
        .def_readonly("z_planes",           &TileReadInfo::z_planes,     "The focal planes the tile carries; 0 for a tile that is not encoded")
        .def_readonly("scale",              &TileReadInfo::scale,        "The layer's SCALE as the file records it")
        .def_readonly("global_index",       &TileReadInfo::global_index, "The global tile index")
        .def_readonly("correction",         &TileReadInfo::correction,   "Which form the read returns: CIPHER where it applied the slide's cipher, DECODED otherwise")
        .def_readonly("resident",           &TileReadInfo::resident,     "False for a remote slide's tile its cache does not hold yet; the reads of a slide Iris.remote serves wait for it, so only a slide opened with a network_fn of the caller's returns it")
        .doc() = "What a read of one tile wrote";

    py::class_<TileGetInfo>                                 (m, "TileGetInfo")
        .def_readonly("length",             &TileGetInfo::length,        "The tile length: pixels across and down")
        .def_readonly("bytes",              &TileGetInfo::bytes,         "The stream's length in bytes; 0 for a tile that is not encoded")
        .def_readonly("encoding",           &TileGetInfo::encoding,      "The tile byte-stream's encoding")
        .def_readonly("z_planes",           &TileGetInfo::z_planes,      "The focal planes the stream carries; 0 for a tile that is not encoded")
        .def_readonly("scale",              &TileGetInfo::scale,         "The layer's SCALE as the file records it")
        .def_readonly("global_index",       &TileGetInfo::global_index,  "The global tile index")
        .def_readonly("resident",           &TileGetInfo::resident,      "As TileReadInfo.resident")
        .doc() = "What get_tile says of a tile, beside its stream";

    // RTM Phantom_01, Phantom_04, Phantom_05, Phantom_06: the request a remote slide hands a network function.
    py::class_<PythonFetchRequest>                          (m, "FetchRequest", py::buffer_protocol())
        .def_buffer(&PythonFetchRequest::buffer)
        .def_property_readonly("source",      [](const PythonFetchRequest& r) { return std::string(r.request.source); }, "The remote file as open_remote_slide named it")
        .def_property_readonly("offset",      [](const PythonFetchRequest& r) { return r.request.range.offset; }, "The first byte of the range to read")
        .def_property_readonly("size",        [](const PythonFetchRequest& r) { return r.request.range.size; }, "The bytes to read")
        .def_property_readonly("tiles",       [](const PythonFetchRequest& r) { return r.request.tiles; }, "The encoded tiles a request carries; 0 for the opening's requests")
        .def_property_readonly("destination", [](const py::object& self) { return py::memoryview(self); },
             "Where they go: a writable memoryview of exactly size bytes in the slide's cache, which keeps the request and the cache alive")
        .def("complete",                      &PythonFetchRequest::complete, py::arg("error") = py::none(),
             "Completes the request, once: with no error after destination is written, with the network function's error otherwise. Raises RuntimeError with what the check of the bytes refused, the error itself included; a request dropped uncompleted is asked for again")
        .def("on_received",                   &PythonFetchRequest::on_received, py::arg("received"),
             "Says the first received bytes of destination are written, as a network function reading the reply in pieces learns it: each tile whose bytes all lie within them is readable now, before the rest arrives. Call it any number of times before complete, the count never falling and at most size; one never called makes every tile readable in complete. Raises RuntimeError naming both counts for one that falls or passes size, and naming the tile for a tile frame refused, that tile alone asked for again")
        .doc() = "One range a remote slide asks a network function for, and its completion";

    // RTM Api_09: the Iris File Extension's cipher enumerations, as append_cipher takes them.
    py::enum_<Iris::File::constants::ModelContracts>       (m, "ModelContract")
        .value("MODEL_CONTRACT_UNDEFINED",          Iris::File::constants::ModelContracts::MODEL_CONTRACT_UNDEFINED)
        .value("MODEL_CONTRACT_RGB_CORRECTIONS",    Iris::File::constants::ModelContracts::MODEL_CONTRACT_RGB_CORRECTIONS);
    py::enum_<Iris::File::constants::CodebookRoles>        (m, "CodebookRole")
        .value("CODEBOOK_ROLE_UNDEFINED",           Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_UNDEFINED)
        .value("CODEBOOK_ROLE_ADDED_AFTER_MODEL",   Iris::File::constants::CodebookRoles::CODEBOOK_ROLE_ADDED_AFTER_MODEL);
    py::enum_<Iris::File::constants::CodebookDtypes>       (m, "CodebookDtype")
        .value("CODEBOOK_DTYPE_UNDEFINED",          Iris::File::constants::CodebookDtypes::CODEBOOK_DTYPE_UNDEFINED)
        .value("CODEBOOK_INT8",                     Iris::File::constants::CodebookDtypes::CODEBOOK_INT8)
        .value("CODEBOOK_FP16",                     Iris::File::constants::CodebookDtypes::CODEBOOK_FP16);

    py::enum_<Iris::File::constants::CipherStreams>        (m, "CipherStream")
        .value("CIPHER_STREAM_UNDEFINED",           Iris::File::constants::CipherStreams::CIPHER_STREAM_UNDEFINED)
        .value("CIPHER_STREAM_VQ_INDICES",          Iris::File::constants::CipherStreams::CIPHER_STREAM_VQ_INDICES);

    // RTM Api_08: the cipher read back, with append_cipher's names.
    py::class_<CipherReadInfo>                              (m, "CipherInfo")
        .def_readonly("layer_start",        &CipherReadInfo::layer_start,      "The first layer the entry serves, 0 the lowest resolution")
        .def_readonly("layer_count",        &CipherReadInfo::layer_count,      "The layers it serves; 0 when no entry serves the layer")
        .def_readonly("model_contract",     &CipherReadInfo::model_contract,   "The contract the model's tensors follow")
        .def_readonly("model",              &CipherReadInfo::model,            "The serialized ONNX ModelProto, copied; empty for none")
        .def_readonly("codebook_role",      &CipherReadInfo::codebook_role,    "How the codebook's entries are applied")
        .def_readonly("codebook_entries",   &CipherReadInfo::codebook_entries, "The codebook's entries, entry 0 included")
        .def_readonly("codebook_values",    &CipherReadInfo::codebook_values,  "The values in each entry")
        .def_readonly("codebook_dtype",     &CipherReadInfo::codebook_dtype,   "Each value's type")
        .def_readonly("codebook_multiplier", &CipherReadInfo::codebook_multiplier, "A value times this is a correction in 8-bit units")
        .def_readonly("codebook",           &CipherReadInfo::codebook,         "The entries one after another, copied; empty for none")
        .def_readonly("tile_streams",       &CipherReadInfo::tile_streams,     "What read_tile_indices reads; undefined for none")
        .def_readonly("model_refusal",      &CipherReadInfo::model_refusal,    "Why ONNX Runtime refused the layer's model, so read_tile returns its tiles as decoded; empty when it was loaded or there is none")
        .doc() = "The cipher entry serving a layer, as get_cipher reads it";
    py::class_<TileIndicesInfo>                             (m, "TileIndicesInfo")
        .def_readonly("cells",              &TileIndicesInfo::cells,           "The indices written: (tile length / 4) squared")
        .def_readonly("stored",             &TileIndicesInfo::stored,          "False when the tile carries no indices and every one is 0")
        .doc() = "What read_tile_indices wrote";

    // RTM Api_10: the Iris File Extension's clinical_encodings, and the stream read back.
    py::enum_<Iris::File::constants::ClinicalEncodings>    (m, "ClinicalEncoding")
        .value("CLINICAL_UNDEFINED",                Iris::File::constants::ClinicalEncodings::CLINICAL_UNDEFINED)
        .value("CLINICAL_HL7_V2",                   Iris::File::constants::ClinicalEncodings::CLINICAL_HL7_V2)
        .value("CLINICAL_FHIR_JSON",                Iris::File::constants::ClinicalEncodings::CLINICAL_FHIR_JSON)
        .value("CLINICAL_FASTFHIR",                 Iris::File::constants::ClinicalEncodings::CLINICAL_FASTFHIR);
    py::class_<ClinicalReadInfo>                            (m, "ClinicalStreamInfo")
        .def_readonly("encoding",           &ClinicalReadInfo::encoding,       "The stream's serialization, as the file declares it; undefined for none")
        .def_readonly("stream",             &ClinicalReadInfo::stream,         "The stream as the file stores it, copied; empty for none")
        .doc() = "The slide's clinical stream, as get_clinical_stream reads it";

    py::class_<CipherAppendInfo>                            (m, "CipherAppendInfo")
        .def_readonly("at",                 &CipherAppendInfo::at,           "The CIPHER block's byte offset, the slide's length before")
        .def_readonly("run_size",           &CipherAppendInfo::run_size,     "The run, CIPHER to the stream offsets: FILE_SUMMARY's CIPHER_RUN_SIZE")
        .def_readonly("total",              &CipherAppendInfo::total,        "The run and the tiles' streams: what the slide grew by")
        .def_readonly("stored_tiles",       &CipherAppendInfo::stored_tiles, "The tiles whose index streams were written")
        .def_readonly("precision",          &CipherAppendInfo::precision,    "The entropy table's probability bits; 0 with no codebook")
        .doc() = "Where append_cipher put the cipher";

    py::class_<IrisSlide::Context_t,  IrisSlide::Context> (m, "Context")
        .doc() = "Iris Slide Context helper class used for access to GPU encoding and decoding methods. Use of a context is most beneficial when encoding or decoding multiple files as it can optimize and orchistrate an encoding queue.";
    
    py::class_<IrisSlide::Slide_t, IrisSlide::Slide>      (m, "Slide")
        .def("get_info", &_get_info)
        .def("read_slide_tile",             &_read_slide_tile,
             py::arg("layer_index") = 0,
             py::arg("tile_index")  = 0)
        .def("read_slide_tile",             &_read_slide_tile_coords,
             py::arg("layer_index") = 0,
             py::arg("x_tile_index")= 0,
             py::arg("y_tile_index")= 0)
        .def("read_tile",                   &_read_tile_then,
             "read_tile given a callback: the read runs on a thread pool and this returns at once; callback(future) follows it, future.result() being the pixels and the TileReadInfo, or raising what the read raised",
             py::arg("layer") = 0,
             py::arg("tile") = 0,
             py::arg("z_plane") = py::none(),
             py::arg("correction") = TileCorrection::CIPHER,
             py::kw_only(),
             py::arg("callback"))
        .def("async_read_tile",             &_async_read_tile,
             "read_tile with its callback: returns at once, and callback(future) follows the read on a thread pool, future.result() being the pixels and the TileReadInfo, or raising what the read raised",
             py::arg("layer"),
             py::arg("tile"),
             py::arg("callback"),
             py::arg("z_plane") = py::none(),
             py::arg("correction") = TileCorrection::CIPHER)
        .def("read_tile",                   &_read_tile,
             "Decode one tile: its [length, length, 4] RGBA array and what the read wrote (TileReadInfo). On a slide opened with open_remote_slide it waits for the tile to be fetched. z_plane names the focal plane, the AV1 stream's shown frame from 0 (Iris-Slide's encoder writes them in Z order); left out, the plane Iris-Slide shows. correction CIPHER, the default, returns the tile corrected by the slide's model and codebook where the slide carries them and this build has ONNX Runtime, DECODED the tile as decoded; TileReadInfo.correction says which it returned. A tile that is not encoded gives an empty array and z_planes 0. Raises RuntimeError when the tile cannot be read.",
             py::arg("layer") = 0,
             py::arg("tile") = 0,
             py::arg("z_plane") = py::none(),
             py::arg("correction") = TileCorrection::CIPHER)
        .def("get_tile",                    &_get_tile,
             "The tile's stream as the file stores it, still encoded, as bytes (a copy), and what get_tile says of it (TileGetInfo); a Z-stacked tile's focal planes are all in its one stream. A tile that is not encoded gives empty bytes and z_planes 0. Raises RuntimeError when the tile cannot be got.",
             py::arg("layer") = 0,
             py::arg("tile") = 0)
        .def("get_cipher",                  &_get_cipher,
            py::arg("layer"),
            "The cipher entry serving the layer: its model, codebook and tile streams, the bytes copied")
        .def("get_clinical_stream",         &_get_clinical_stream,
            "The slide's clinical stream (the patient, the request and its interpretation) as the file stores it, unparsed, and its encoding (ClinicalStreamInfo); a slide with none gives empty bytes and CLINICAL_UNDEFINED. Raises RuntimeError when the stream cannot be read")
        .def("read_tile_indices",           &_read_tile_indices,
            py::arg("layer"), py::arg("tile"),
            "The tile's VQ indices as a [length / 4, length / 4] uint16 array, and whether the tile stores them")
        .def("get_tile_read_info",          &_get_tile_read_info,
             "What read_tile would write, with nothing decoded",
             py::arg("layer") = 0,
             py::arg("tile") = 0,
             py::arg("z_plane") = py::none(),
             py::arg("correction") = TileCorrection::CIPHER)
        .def("read_slide_tile_channels",    &_read_slide_tile_channels,
             "The tile's red, green and blue as a [3, length, length] numpy array, length the slide's tile length",
             py::arg("layer_index") = 0,
             py::arg("tile_index")  = 0)
        .def("get_associated_image_info",   &_get_associated_image_info,
             "Return image information about an associated image such as label or thumbnail",
             py::arg("image_label"))
        .def("read_associated_image",       &_read_associated_image,
             "Return a pixel array containing an associated image such as a label or thubnail in R8G8B8A8 format [width,height,4] numpy array",
             py::arg("image_label"))
        .doc() = "Iris Slide Slide (distinct from Iris Core Slide, loader class) is a light-weight wrapper around a whole slide image file used to access slide information and raw image data";
    
    // FUNCTION DEFINITIONS
    m.def("get_codec_version", &IrisSlide::_get_codec_version,
          "Get version of the Iris Slide module specifically, which is distinct from the overall Iris version (Iris.Core.get_version())");
    
    m.def("validate_slide_path", &IrisSlide::_validate_slide,
          "Method to validate a whole slide image file to assess if the file path can produce a valid Iris Slide Slide. Returns a Result with possible erorr message on failure",
          py::arg("file_path"));
    
    m.def("append_cipher",      &_append_cipher,
          "Append a cipher to the slide at slide, in place: the ONNX model serving layer_count layers from layer_start (layer 0 the lowest resolution), and, with a codebook role, the codebook (codebook_entries entries of codebook_values values of codebook_dtype, as bytes, entry 0 all zero) and each tile of those layers' indices, one uint16 array a tile in tile offsets order, (tile length / 4) squared of them, an empty array omitting the tile's stream; coded in lanes rANS lanes. Copy the slide first to keep it unchanged. Returns where the cipher went (CipherAppendInfo); raises RuntimeError naming what it refuses, the slide left as it was",
          py::arg("slide"), py::arg("layer_start"), py::arg("layer_count"), py::arg("model"),
          py::arg("model_contract"),
          py::arg("codebook_role")    = CIPHER_APPEND_DEFAULTS.codebook.role,
          py::arg("codebook_entries") = CIPHER_APPEND_DEFAULTS.codebook.entries,
          py::arg("codebook_values")  = CIPHER_APPEND_DEFAULTS.codebook.values,
          py::arg("codebook_dtype")   = CIPHER_APPEND_DEFAULTS.codebook.dtype,
          py::arg("codebook_multiplier") = CIPHER_APPEND_DEFAULTS.codebook.multiplier,
          py::arg("codebook")         = py::bytes(),
          py::arg("tile_indices")     = std::vector<TileIndicesArray>(),
          py::arg("lanes")            = CIPHER_APPEND_DEFAULTS.lanes);

    // RTM Phantom_01, Phantom_04, Phantom_06, Phantom_09
    m.def("open_remote_slide",  &_open_remote_slide,
          "Open the remote slide at source without downloading it: its header and the blocks the header names are fetched now, two range requests (three for a slide written without IFE's file summary), and each tile the first time it is read, in requests sized from the link the requests measure, or of request_least to request_most bytes when both are given, keeping at most capacity bytes of tiles (0: as many as the file holds). With no network_fn, source is an HTTP or HTTPS URL that serves byte ranges (an object store's, say; another scheme raises ValueError), read through Iris.remote, and the Slide's reads wait for their tiles. The file's size comes from its header, in the first request, so nothing is asked of the host before. With a network_fn(request) of your own, which reads request.size bytes of request.source from request.offset into request.destination and calls request.complete(), now or later on any thread, reads of a tile not yet arrived return resident False, and fetch_tiles hands the requests for the tiles they queued to network_fn. keep_retrieved_tile_indices keeps each tile that arrives for drain_on_received_callbacks. Raises RuntimeError naming the source when the host does not serve ranges or the file is refused",
          py::arg("source"),
          py::arg("codec_context")  = IrisSlide::Context(),
          py::arg("request_least")  = py::none(),
          py::arg("request_most")   = py::none(),
          py::arg("capacity")       = Iris::File::Size {0},
          py::arg("keep_retrieved_tile_indices") = false,
          py::arg("network_fn")     = py::none());
    m.def("fetch_tiles",        &_fetch_tiles,
          "Hands network_fn the slide's next request for the tiles its reads found missing, one run of wanted tiles, and returns whether network_fn was called: call it until it returns False to have every run in flight at once. A failed request's tiles come first. False for a slide opened from a file. An exception network_fn raises is raised here, the request asked for again",
          py::arg("slide"), py::arg("network_fn"));
    m.def("drain_on_received_callbacks", &_drain_on_received_callbacks,
          "Calls on_tiles_received on this thread, once, with a list of (layer, tile) for every tile of the slide that arrived since the last drain, in the order they arrived, and not at all when none has. Kept only for a slide opened with keep_retrieved_tile_indices",
          py::arg("slide"), py::arg("on_tiles_received"));
    m.def("want_tiles",         &_want_tiles,
          "Says which tiles of the slide are still wanted, the tiles in view, as a list of (layer, tile): each not yet arrived nor in flight is wanted and queued, and a queued tile neither in the latest list nor read since is let go when fetch_tiles reaches it, and no request carries it. Calls on_released on this thread, once, with a list of (layer, tile) for every tile let go since the last call, and not at all when none was, so a caller awaiting them reads them again when they come back into view. Nothing for a slide opened from a file. Raises RuntimeError naming a layer or tile the slide does not have, nothing changed",
          py::arg("slide"), py::arg("wanted"), py::arg("on_released"));
    m.def("open_slide",         &_open_slide,
          "Method to open a whole slide image file at the given file path with optional Iris Slide Context for efficiency and GPU optimizations as well as a write_access boolean flag request mutable access. Returns a NULL object on failure. For more information about failure, use validate_slide_path and examine the result.message",
          py::arg("file_path"),
          py::arg("codec_context")  = IrisSlide::Context(),
          py::arg("write_access")   = false);
    
}

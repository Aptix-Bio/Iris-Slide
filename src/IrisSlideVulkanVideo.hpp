//
//  IrisSlideVulkanVideo.hpp
//  RTM Encode_38
//
//  The open build's minimal hardware AV1 path: one VK_KHR_video_encode_av1 session, a tile a submission, used where no
//  parent build's device is built in and the platform offers Vulkan video encode; libaom otherwise. The CPU makes each
//  tile 4:2:0, and the reconstruction is dav1d's.
//
//  Asynchronous, as the device hook is: a worker hands it a tile and moves on, and the tile's completion is called once,
//  later, from the encoder's own thread (style guide, nothing on a hot path waits).
//
#ifndef IrisSlideVulkanVideo_hpp
#define IrisSlideVulkanVideo_hpp
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace IrisSlide {
class GpuDevice_t;   // IrisSlideGpuDevice.hpp: the open build's one device, whose AV1 encode queue this drives
/// A tile's completion: its stream, a whole AV1 temporal unit (temporal delimiter, sequence header, frame), and an empty
/// error; or no stream and the error the device met. Called once, from the encoder's thread.
using Av1TileDone = std::function<void(std::vector<std::uint8_t> stream, std::string error)>;
}
namespace IrisSlide::VulkanVideo {
class Av1Encoder {
public:
    /// The AV1 encoder of @p device (made with encodes_av1), for tiles @p tile_length a side; it drives
    /// the device's encode queue and holds the device while it lives. Throws std::exception naming what is missing (a
    /// device without an AV1 encode queue, a tile size it refuses), so the caller uses libaom.
    Av1Encoder (std::uint32_t tile_length, std::shared_ptr<GpuDevice_t> device);
    ~Av1Encoder ();
    Av1Encoder (const Av1Encoder&) = delete;
    Av1Encoder& operator= (const Av1Encoder&) = delete;
    /// Any thread: @p i420 (tile_length² luma, then U, then V, read only during the call) at AV1 q-index @p qindex;
    /// @p done is called once from the encoder's thread with the tile's stream (temporal delimiter, sequence header,
    /// frame) or an error.
    void encode (std::span<const std::uint8_t> i420, std::uint32_t qindex, Av1TileDone done);
private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};
} // namespace IrisSlide::VulkanVideo
#endif /* IrisSlideVulkanVideo_hpp */

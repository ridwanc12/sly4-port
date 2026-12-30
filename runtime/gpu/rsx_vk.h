// The RSX renderer on Vulkan (docs/GPU.md): RSX surfaces become Vulkan images,
// programs are translated to SPIR-V, vertex data and textures are converted from guest
// memory, and at each flip the display buffer is copied to a "front" image that the
// window shows (or that is written to a PNG file).
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "gpu/vulkan_context.h"
#include "rsx/rsx_backend.h"

namespace sly4::rsx {

struct VulkanRendererOptions {
    std::string dump_dir;  // write the front image of every `dump_every` flips here as PNG
    uint32_t dump_every = 0;
    uint32_t dump_first = 0;  // and only from this flip on
    double scale = 1;         // surfaces this many times larger than on the PS3
    // With it the renderer smooths edges: a copy into such a picture in main memory and back stands
    // for the smoothing of the surface it comes from (kernel/edge_smoothing.h).
    std::function<bool(const GuestMemory&, GuestAddr)> smoothing_picture;
    bool smooth = true;  // false: these copies are left out and nothing is smoothed
    bool basic_depth = false;  // use depth like a card without D24S8 and without copies of it in another size
    std::string store_dir;    // where shaders and pipelines are kept between runs (shader_store.h)
};

class VulkanRenderer : public Backend {
public:
    virtual ~VulkanRenderer() = default;
    // The image to show (TRANSFER_SRC_OPTIMAL), updated at each flip.
    virtual VulkanContext::Source front() = 0;
    virtual void summary() = 0;
};

std::unique_ptr<VulkanRenderer> create_vulkan_renderer(VulkanContext& ctx, const VulkanRendererOptions& opt);

}  // namespace sly4::rsx

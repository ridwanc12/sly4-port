// Depth copies for cards that can not blit depth or have no D24S8 (most cards of AMD): a draw or a compute shader does it.
#pragma once

#include <map>
#include <memory>
#include <utility>

#include "gpu/vk_functions.h"

namespace sly4 {

class DepthPass {
public:
    struct Picture {
        uint64_t id = 0;  // never used again for another picture
        VkImage image = VK_NULL_HANDLE;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;
    };
    struct Rect {
        uint32_t x = 0, y = 0, w = 0, h = 0;
    };

    ~DepthPass();
    static std::unique_ptr<DepthPass> create(VkDevice dev);
    // false: the card must be done with all copies before clear() makes room for the next one.
    bool room() const { return sets_.size() < kSets; }
    void clear();
    // Nearest neighbour, without the stencil. from: SHADER_READ_ONLY_OPTIMAL, to: DEPTH_STENCIL_ATTACHMENT_OPTIMAL.
    bool copy(VkCommandBuffer c, const Picture& from, const Rect& src, const Picture& to, const Rect& dst);
    // Depth in 24 bits, the lowest 8 in red. to: RGBA8 with storage usage, in VK_IMAGE_LAYOUT_GENERAL.
    bool to_color(VkCommandBuffer c, const Picture& from, uint32_t first_line, const Picture& to);

private:
    static constexpr uint32_t kSets = 64;
    struct Set {
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkImageView from = VK_NULL_HANDLE, to = VK_NULL_HANDLE;
    };

    bool init();
    VkImageView view(const Picture& p, VkImageAspectFlags aspect);
    VkDescriptorSet set(const Picture& from, const Picture* color);
    VkPipeline copy_pipeline(VkFormat f);

    VkDevice dev_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline to_color_ = VK_NULL_HANDLE;
    std::map<VkFormat, VkPipeline> copy_;
    std::map<std::pair<uint64_t, uint64_t>, Set> sets_;
};

}  // namespace sly4

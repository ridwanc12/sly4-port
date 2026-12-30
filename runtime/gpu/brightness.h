// The brightness setting of the game. The PS3 does it in the video output, here the card changes the finished picture.
#pragma once

#include <memory>

#include "gpu/vk_functions.h"

namespace sly4 {

class Brightness {
public:
    ~Brightness();
    static std::unique_ptr<Brightness> create(VkDevice dev);
    // Before another picture the card must be done with the last one.
    bool fits(VkImageView picture) const { return picture == picture_; }
    // The picture is RGBA8 with storage usage, in VK_IMAGE_LAYOUT_GENERAL.
    void record(VkCommandBuffer c, VkImageView picture, uint32_t w, uint32_t h, float gamma);

private:
    bool init();

    VkDevice dev_ = VK_NULL_HANDLE;
    VkImageView picture_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet set_ = VK_NULL_HANDLE;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipeline_ = VK_NULL_HANDLE;
};

}  // namespace sly4

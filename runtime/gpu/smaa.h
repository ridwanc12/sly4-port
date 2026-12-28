// Smooths the edges of a finished picture on the graphics card: SMAA 1x (gpu/smaa, MIT license).
// It stands in for the edge smoothing that the game does on the SPUs.
#pragma once

#include <memory>

#include "gpu/vk_functions.h"

namespace sly4 {

class Smaa {
public:
    ~Smaa();
    // Pictures of this format, which are color attachments and the source of copies.
    static std::unique_ptr<Smaa> create(VkPhysicalDevice gpu, VkDevice dev, VkFormat format);
    // The picture is in COLOR_ATTACHMENT_OPTIMAL before and after. False if there is no memory for
    // the work images; nothing is recorded then.
    // Before a picture of another size the card must be done with the last one.
    bool fits(uint32_t w, uint32_t h) const { return w == w_ && h == h_; }
    bool record(VkCommandBuffer c, VkImage picture, VkImageView view, uint32_t w, uint32_t h);

private:
    struct Target {
        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    enum { kPicture, kEdges, kArea, kSearch, kWeights, kTargets };

    bool init();
    bool make(Target& t, uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage);
    void destroy(Target& t);
    bool make_pipelines();
    bool make_tables();
    bool resize(uint32_t w, uint32_t h);
    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted) const;

    VkDevice dev_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkPhysicalDeviceMemoryProperties memory_{};
    Target t_[kTargets];
    uint32_t w_ = 0, h_ = 0;
    bool tables_sent_ = false;
    VkBuffer staging_ = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory_ = VK_NULL_HANDLE;
    VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkDescriptorSet sets_[3]{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pass_[3]{};
};

}  // namespace sly4

#include "gpu/smaa.h"

#include <cstring>
#include <iterator>

#include "core/log.h"
#include "gpu/smaa/AreaTex.h"
#include "gpu/smaa/SearchTex.h"

namespace sly4 {

using namespace vk;

namespace {

#include "gpu/smaa/smaa_spv.inl"

constexpr VkFormat kEdgeFormat = VK_FORMAT_R8G8_UNORM, kWeightFormat = VK_FORMAT_R8G8B8A8_UNORM;

struct Code {
    const uint32_t* words;
    size_t bytes;
};
constexpr Code kVertex[3] = {{smaa_vert_0, sizeof(smaa_vert_0)}, {smaa_vert_1, sizeof(smaa_vert_1)}, {smaa_vert_2, sizeof(smaa_vert_2)}};
constexpr Code kFragment[3] = {{smaa_frag_0, sizeof(smaa_frag_0)}, {smaa_frag_1, sizeof(smaa_frag_1)}, {smaa_frag_2, sizeof(smaa_frag_2)}};

// Waits for the picture in every earlier step and makes it ready for every later one.
void change(VkCommandBuffer c, VkImage image, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(c, &dep);
}

}  // namespace

std::unique_ptr<Smaa> Smaa::create(VkPhysicalDevice gpu, VkDevice dev, VkFormat format) {
    std::unique_ptr<Smaa> s(new Smaa);
    s->dev_ = dev;
    s->format_ = format;
    vkGetPhysicalDeviceMemoryProperties(gpu, &s->memory_);
    if (s->init()) return s;
    SLY4_ERROR("RSX: the edge smoothing could not start");
    return nullptr;
}

Smaa::~Smaa() {
    for (VkPipeline p : pass_) vkDestroyPipeline(dev_, p, nullptr);
    vkDestroyPipelineLayout(dev_, layout_, nullptr);
    vkDestroyDescriptorPool(dev_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
    vkDestroySampler(dev_, linear_, nullptr);
    vkDestroySampler(dev_, nearest_, nullptr);
    vkDestroyBuffer(dev_, staging_, nullptr);
    vkFreeMemory(dev_, staging_memory_, nullptr);
    for (Target& t : t_) destroy(t);
}

uint32_t Smaa::memory_type(uint32_t bits, VkMemoryPropertyFlags wanted) const {
    for (uint32_t i = 0; i < memory_.memoryTypeCount; ++i)
        if ((bits >> i & 1) && (memory_.memoryTypes[i].propertyFlags & wanted) == wanted) return i;
    return UINT32_MAX;
}

void Smaa::destroy(Target& t) {
    vkDestroyImageView(dev_, t.view, nullptr);
    vkDestroyImage(dev_, t.image, nullptr);
    vkFreeMemory(dev_, t.memory, nullptr);
    t = Target{};
}

bool Smaa::make(Target& t, uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage) {
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = f;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(dev_, &ci, nullptr, &t.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev_, t.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev_, &ai, nullptr, &t.memory) != VK_SUCCESS) return false;
    vkBindImageMemory(dev_, t.image, t.memory, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = f;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return vkCreateImageView(dev_, &vi, nullptr, &t.view) == VK_SUCCESS;
}

bool Smaa::init() {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(dev_, &si, nullptr, &nearest_) != VK_SUCCESS) return false;
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(dev_, &si, nullptr, &linear_) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding bindings[kTargets]{};
    for (uint32_t i = 0; i < kTargets; ++i)
        bindings[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = kTargets;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev_, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * kTargets};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 3;
    pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev_, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    const VkDescriptorSetLayout layouts[3] = {set_layout_, set_layout_, set_layout_};
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 3;
    ai.pSetLayouts = layouts;
    if (vkAllocateDescriptorSets(dev_, &ai, sets_) != VK_SUCCESS) return false;

    const VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout_;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev_, &pli, nullptr, &layout_) != VK_SUCCESS) return false;
    return make_pipelines() && make_tables();
}

bool Smaa::make_pipelines() {
    const VkFormat formats[3] = {kEdgeFormat, kWeightFormat, format_};
    for (int i = 0; i < 3; ++i) {
        VkPipelineShaderStageCreateInfo stages[2]{};
        bool made = true;
        for (int s = 0; s < 2; ++s) {
            const Code& code = s ? kFragment[i] : kVertex[i];
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = code.bytes;
            mi.pCode = code.words;
            stages[s].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            stages[s].stage = s ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
            stages[s].pName = "main";
            made = made && vkCreateShaderModule(dev_, &mi, nullptr, &stages[s].module) == VK_SUCCESS;
        }
        VkPipelineVertexInputStateCreateInfo vertex{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        viewport.viewportCount = viewport.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        raster.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo samples{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState all{};
        all.colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 1;
        blend.pAttachments = &all;
        const VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = states;
        VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &formats[i];
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        ci.pNext = &rendering;
        ci.stageCount = 2;
        ci.pStages = stages;
        ci.pVertexInputState = &vertex;
        ci.pInputAssemblyState = &assembly;
        ci.pViewportState = &viewport;
        ci.pRasterizationState = &raster;
        ci.pMultisampleState = &samples;
        ci.pColorBlendState = &blend;
        ci.pDynamicState = &dynamic;
        ci.layout = layout_;
        made = made && vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &pass_[i]) == VK_SUCCESS;
        for (auto& s : stages) vkDestroyShaderModule(dev_, s.module, nullptr);
        if (!made) return false;
    }
    return true;
}

bool Smaa::make_tables() {
    if (!make(t_[kArea], AREATEX_WIDTH, AREATEX_HEIGHT, VK_FORMAT_R8G8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !make(t_[kSearch], SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return false;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = AREATEX_SIZE + SEARCHTEX_SIZE;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(dev_, &bi, nullptr, &staging_) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev_, staging_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (ai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev_, &ai, nullptr, &staging_memory_) != VK_SUCCESS) return false;
    vkBindBufferMemory(dev_, staging_, staging_memory_, 0);
    void* p = nullptr;
    if (vkMapMemory(dev_, staging_memory_, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) return false;
    std::memcpy(p, areaTexBytes, AREATEX_SIZE);
    std::memcpy(static_cast<uint8_t*>(p) + AREATEX_SIZE, searchTexBytes, SEARCHTEX_SIZE);
    return true;
}

bool Smaa::resize(uint32_t w, uint32_t h) {
    w_ = h_ = 0;
    for (int i : {kPicture, kEdges, kWeights}) destroy(t_[i]);
    if (!make(t_[kPicture], w, h, format_, VK_IMAGE_USAGE_TRANSFER_DST_BIT) || !make(t_[kEdges], w, h, kEdgeFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !make(t_[kWeights], w, h, kWeightFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return false;
    // A set only names what its pass reads: the image that the pass draws into is not in it.
    constexpr uint32_t reads[3] = {1u << kPicture, 1u << kEdges | 1u << kArea | 1u << kSearch, 1u << kPicture | 1u << kWeights};
    VkDescriptorImageInfo infos[kTargets];
    for (uint32_t i = 0; i < kTargets; ++i)
        infos[i] = {i == kSearch ? nearest_ : linear_, t_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (int pass = 0; pass < 3; ++pass)
        for (uint32_t i = 0; i < kTargets; ++i) {
            if (!(reads[pass] >> i & 1)) continue;
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            write.dstSet = sets_[pass];
            write.dstBinding = i;
            write.descriptorCount = 1;
            write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            write.pImageInfo = &infos[i];
            vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
        }
    w_ = w;
    h_ = h;
    return true;
}

bool Smaa::record(VkCommandBuffer c, VkImage picture, VkImageView view, uint32_t w, uint32_t h) {
    if (!fits(w, h) && !resize(w, h)) return false;
    constexpr VkImageLayout kUndefined = VK_IMAGE_LAYOUT_UNDEFINED, kInto = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            kFrom = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            kDraw = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const VkImageSubresourceLayers one{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    if (!tables_sent_) {
        tables_sent_ = true;
        const auto send = [&](int i, VkDeviceSize at, VkExtent3D size) {
            change(c, t_[i].image, kUndefined, kInto);
            VkBufferImageCopy copy{};
            copy.bufferOffset = at;
            copy.imageSubresource = one;
            copy.imageExtent = size;
            vkCmdCopyBufferToImage(c, staging_, t_[i].image, kInto, 1, &copy);
            change(c, t_[i].image, kInto, kRead);
        };
        send(kArea, 0, {AREATEX_WIDTH, AREATEX_HEIGHT, 1});
        send(kSearch, AREATEX_SIZE, {SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1});
    }
    change(c, picture, kDraw, kFrom);
    change(c, t_[kPicture].image, kUndefined, kInto);
    VkImageCopy copy{};
    copy.srcSubresource = copy.dstSubresource = one;
    copy.extent = {w, h, 1};
    vkCmdCopyImage(c, picture, kFrom, t_[kPicture].image, kInto, 1, &copy);
    change(c, t_[kPicture].image, kInto, kRead);
    change(c, picture, kFrom, kDraw);

    const float metrics[4] = {1.0f / float(w), 1.0f / float(h), float(w), float(h)};
    vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(metrics), metrics);
    const VkViewport viewport{0, 0, float(w), float(h), 0, 1};
    const VkRect2D area{{0, 0}, {w, h}};
    vkCmdSetViewport(c, 0, 1, &viewport);
    vkCmdSetScissor(c, 0, 1, &area);
    for (int pass = 0; pass < 3; ++pass) {
        const VkImageView into[3] = {t_[kEdges].view, t_[kWeights].view, view};
        const VkImage image = pass == 0 ? t_[kEdges].image : t_[kWeights].image;
        if (pass < 2) change(c, image, kUndefined, kDraw);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = into[pass];
        color.imageLayout = kDraw;
        color.loadOp = pass == 0 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;  // the first pass skips pixels
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea = area;
        info.layerCount = 1;
        info.colorAttachmentCount = 1;
        info.pColorAttachments = &color;
        vkCmdBeginRendering(c, &info);
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pass_[pass]);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &sets_[pass], 0, nullptr);
        vkCmdDraw(c, 3, 1, 0, 0);
        vkCmdEndRendering(c);
        if (pass < 2) change(c, image, kDraw, kRead);
    }
    change(c, picture, kDraw, kDraw);
    return true;
}

}  // namespace sly4

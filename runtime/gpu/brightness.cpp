#include "gpu/brightness.h"

#include "core/log.h"

namespace sly4 {

using namespace vk;

namespace {

#include "gpu/brightness/brightness_spv.inl"

}  // namespace

std::unique_ptr<Brightness> Brightness::create(VkDevice dev) {
    std::unique_ptr<Brightness> b(new Brightness);
    b->dev_ = dev;
    if (b->init()) return b;
    SLY4_ERROR("RSX: the brightness setting could not start");
    return nullptr;
}

Brightness::~Brightness() {
    vkDestroyPipeline(dev_, pipeline_, nullptr);
    vkDestroyPipelineLayout(dev_, layout_, nullptr);
    vkDestroyDescriptorPool(dev_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
}

bool Brightness::init() {
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 1;
    li.pBindings = &binding;
    if (vkCreateDescriptorSetLayout(dev_, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = pi.poolSizeCount = 1;
    pi.pPoolSizes = &size;
    if (vkCreateDescriptorPool(dev_, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    if (vkAllocateDescriptorSets(dev_, &ai, &set_) != VK_SUCCESS) return false;
    const VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(float)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = pli.pushConstantRangeCount = 1;
    pli.pSetLayouts = &set_layout_;
    pli.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev_, &pli, nullptr, &layout_) != VK_SUCCESS) return false;

    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(brightness_comp);
    mi.pCode = brightness_comp;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.pName = "main";
    ci.layout = layout_;
    const bool made = vkCreateShaderModule(dev_, &mi, nullptr, &ci.stage.module) == VK_SUCCESS &&
                      vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline_) == VK_SUCCESS;
    vkDestroyShaderModule(dev_, ci.stage.module, nullptr);
    return made;
}

void Brightness::record(VkCommandBuffer c, VkImageView picture, uint32_t w, uint32_t h, float gamma) {
    if (picture_ != picture) {
        picture_ = picture;
        const VkDescriptorImageInfo info{VK_NULL_HANDLE, picture, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set_;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &info;
        vkUpdateDescriptorSets(dev_, 1, &write, 0, nullptr);
    }
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
    vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(gamma), &gamma);
    vkCmdDispatch(c, (w + 7) / 8, (h + 7) / 8, 1);
}

}  // namespace sly4

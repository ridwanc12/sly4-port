#include "gpu/depth_pass.h"

#include "core/log.h"

namespace sly4 {

using namespace vk;

namespace {

#include "gpu/depth/depth_spv.inl"

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

struct Module {
    template <size_t N>
    Module(VkDevice d, const uint32_t (&code)[N]) : dev(d) {
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = sizeof(code);
        mi.pCode = code;
        if (vkCreateShaderModule(dev, &mi, nullptr, &handle) != VK_SUCCESS) handle = VK_NULL_HANDLE;
    }
    ~Module() { vkDestroyShaderModule(dev, handle, nullptr); }
    VkPipelineShaderStageCreateInfo stage(VkShaderStageFlagBits s) const {
        VkPipelineShaderStageCreateInfo si{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
        si.stage = s;
        si.module = handle;
        si.pName = "main";
        return si;
    }
    VkDevice dev;
    VkShaderModule handle = VK_NULL_HANDLE;
};

}  // namespace

std::unique_ptr<DepthPass> DepthPass::create(VkDevice dev) {
    std::unique_ptr<DepthPass> p(new DepthPass);
    p->dev_ = dev;
    if (p->init()) return p;
    SLY4_ERROR("RSX: the depth copies could not start");
    return nullptr;
}

DepthPass::~DepthPass() {
    clear();
    for (auto& [format, pipeline] : copy_) vkDestroyPipeline(dev_, pipeline, nullptr);
    vkDestroyPipeline(dev_, to_color_, nullptr);
    vkDestroyPipelineLayout(dev_, layout_, nullptr);
    vkDestroyDescriptorPool(dev_, pool_, nullptr);
    vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
}

void DepthPass::clear() {
    for (auto& [key, s] : sets_) {
        vkDestroyImageView(dev_, s.from, nullptr);
        vkDestroyImageView(dev_, s.to, nullptr);
    }
    if (!sets_.empty()) vkResetDescriptorPool(dev_, pool_, 0);
    sets_.clear();
}

bool DepthPass::init() {
    const VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, kPushStages, nullptr},
                                                      {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev_, &li, nullptr, &set_layout_) != VK_SUCCESS) return false;
    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = kSets;
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(dev_, &pi, nullptr, &pool_) != VK_SUCCESS) return false;
    const VkPushConstantRange push{kPushStages, 0, 4 * sizeof(float)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = pli.pushConstantRangeCount = 1;
    pli.pSetLayouts = &set_layout_;
    pli.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(dev_, &pli, nullptr, &layout_) != VK_SUCCESS) return false;

    const Module compute(dev_, depth_comp);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = compute.stage(VK_SHADER_STAGE_COMPUTE_BIT);
    ci.layout = layout_;
    return compute.handle && vkCreateComputePipelines(dev_, VK_NULL_HANDLE, 1, &ci, nullptr, &to_color_) == VK_SUCCESS;
}

VkPipeline DepthPass::copy_pipeline(VkFormat f) {
    if (const auto it = copy_.find(f); it != copy_.end()) return it->second;
    const Module vert(dev_, depth_vert), frag(dev_, depth_frag);
    const VkPipelineShaderStageCreateInfo stages[2] = {vert.stage(VK_SHADER_STAGE_VERTEX_BIT), frag.stage(VK_SHADER_STAGE_FRAGMENT_BIT)};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dynamic;
    VkPipelineRenderingCreateInfo pr{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    pr.depthAttachmentFormat = f;
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gi.pNext = &pr;
    gi.stageCount = 2;
    gi.pStages = stages;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = layout_;
    VkPipeline p = VK_NULL_HANDLE;
    if (vert.handle && frag.handle && vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gi, nullptr, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    if (!p) SLY4_ERROR("RSX: no depth copy for format %d", int(f));
    return copy_[f] = p;
}

VkImageView DepthPass::view(const Picture& p, VkImageAspectFlags aspect) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = p.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = p.format;
    vi.subresourceRange = {aspect, 0, 1, 0, 1};
    VkImageView v = VK_NULL_HANDLE;
    return vkCreateImageView(dev_, &vi, nullptr, &v) == VK_SUCCESS ? v : VK_NULL_HANDLE;
}

VkDescriptorSet DepthPass::set(const Picture& from, const Picture* color) {
    const auto [it, added] = sets_.try_emplace({from.id, color ? color->id : 0});
    Set& s = it->second;
    if (!added) return s.set;
    s.from = view(from, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (color) s.to = view(*color, VK_IMAGE_ASPECT_COLOR_BIT);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout_;
    if (!s.from || (color && !s.to) || vkAllocateDescriptorSets(dev_, &ai, &s.set) != VK_SUCCESS) return s.set = VK_NULL_HANDLE;
    const VkDescriptorImageInfo info[2] = {{VK_NULL_HANDLE, s.from, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                           {VK_NULL_HANDLE, s.to, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = s.set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[i].pImageInfo = &info[i];
    }
    vkUpdateDescriptorSets(dev_, color ? 2 : 1, writes, 0, nullptr);
    return s.set;
}

bool DepthPass::copy(VkCommandBuffer c, const Picture& from, const Rect& src, const Picture& to, const Rect& dst) {
    const VkPipeline pipeline = copy_pipeline(to.format);
    const VkDescriptorSet s = pipeline ? set(from, nullptr) : VK_NULL_HANDLE;
    if (!s) return false;
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    da.imageView = to.view;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{int32_t(dst.x), int32_t(dst.y)}, {dst.w, dst.h}};
    ri.layerCount = 1;
    ri.pDepthAttachment = &da;
    vkCmdBeginRendering(c, &ri);
    const VkViewport viewport{float(dst.x), float(dst.y), float(dst.w), float(dst.h), 0, 1};
    vkCmdSetViewport(c, 0, 1, &viewport);
    vkCmdSetScissor(c, 0, 1, &ri.renderArea);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &s, 0, nullptr);
    const float sx = float(src.w) / float(dst.w), sy = float(src.h) / float(dst.h);
    const float push[4] = {sx, sy, float(src.x) - float(dst.x) * sx, float(src.y) - float(dst.y) * sy};
    vkCmdPushConstants(c, layout_, kPushStages, 0, sizeof(push), push);
    vkCmdDraw(c, 3, 1, 0, 0);
    vkCmdEndRendering(c);
    return true;
}

bool DepthPass::to_color(VkCommandBuffer c, const Picture& from, uint32_t first_line, const Picture& to) {
    const VkDescriptorSet s = set(from, &to);
    if (!s) return false;
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, to_color_);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &s, 0, nullptr);
    const int32_t push[4] = {int32_t(first_line), 0, 0, 0};
    vkCmdPushConstants(c, layout_, kPushStages, 0, sizeof(push), push);
    vkCmdDispatch(c, (to.width + 7) / 8, (to.height + 7) / 8, 1);
    return true;
}

}  // namespace sly4

#include "render/vk_pipeline.h"
#include "core/log.h"
#include "io/world_codec.h"

#include <fstream>

namespace voxel {

VkShaderModule loadShaderModule(VkDevice device, const std::string& spvPath) {
    std::ifstream file(pathFromUtf8(spvPath), std::ios::ate | std::ios::binary);
    if (!file.is_open()) {
        log::error("Failed to open SPIR-V shader file: %s", spvPath.c_str());
        return VK_NULL_HANDLE;
    }

    const std::streamsize fileSize = file.tellg();
    if (fileSize <= 0 || (fileSize % 4) != 0) {
        log::error("Invalid SPIR-V file size (%lld bytes): %s",
                   static_cast<long long>(fileSize), spvPath.c_str());
        return VK_NULL_HANDLE;
    }

    std::vector<uint32_t> code(static_cast<size_t>(fileSize) / sizeof(uint32_t));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), fileSize);

    VkShaderModuleCreateInfo createInfo{};
    createInfo.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    createInfo.codeSize = static_cast<size_t>(fileSize);
    createInfo.pCode    = code.data();

    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &createInfo, nullptr, &module) != VK_SUCCESS) {
        log::error("vkCreateShaderModule failed for: %s", spvPath.c_str());
        return VK_NULL_HANDLE;
    }
    return module;
}

GraphicsPipelineBuilder::GraphicsPipelineBuilder() {
    m_inputAssembly.sType                  = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    m_inputAssembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    m_inputAssembly.primitiveRestartEnable = VK_FALSE;

    m_rasterizer.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    m_rasterizer.depthClampEnable        = VK_FALSE;
    m_rasterizer.rasterizerDiscardEnable = VK_FALSE;
    m_rasterizer.polygonMode             = VK_POLYGON_MODE_FILL;
    m_rasterizer.lineWidth               = 1.0f;
    m_rasterizer.cullMode                = VK_CULL_MODE_NONE;
    m_rasterizer.frontFace               = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    m_rasterizer.depthBiasEnable         = VK_FALSE;

    m_multisampling.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    m_multisampling.sampleShadingEnable  = VK_FALSE;
    m_multisampling.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    disableBlending();
    disableDepthTest();
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setShaders(VkShaderModule vertShader,
                                                             VkShaderModule fragShader) {
    m_shaderStages.clear();

    VkPipelineShaderStageCreateInfo vert{};
    vert.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    vert.stage  = VK_SHADER_STAGE_VERTEX_BIT;
    vert.module = vertShader;
    vert.pName  = "main";

    VkPipelineShaderStageCreateInfo frag{};
    frag.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    frag.stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    frag.module = fragShader;
    frag.pName  = "main";

    m_shaderStages.push_back(vert);
    m_shaderStages.push_back(frag);
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setInputTopology(VkPrimitiveTopology topology) {
    m_inputAssembly.topology = topology;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setPolygonMode(VkPolygonMode mode) {
    m_rasterizer.polygonMode = mode;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setCullMode(VkCullModeFlags cullMode,
                                                              VkFrontFace frontFace) {
    m_rasterizer.cullMode  = cullMode;
    m_rasterizer.frontFace = frontFace;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setColorAttachmentFormat(VkFormat format) {
    m_colorAttachmentFormats = { format };
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setColorAttachmentFormats(const std::vector<VkFormat>& formats) {
    m_colorAttachmentFormats = formats;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setDepthFormat(VkFormat format) {
    m_depthFormat = format;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::disableDepthTest() {
    m_depthStencil                  = {};
    m_depthStencil.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    m_depthStencil.depthTestEnable  = VK_FALSE;
    m_depthStencil.depthWriteEnable = VK_FALSE;
    m_depthStencil.depthCompareOp   = VK_COMPARE_OP_ALWAYS;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::enableDepthTest(bool depthWriteEnable,
                                                                  VkCompareOp op) {
    m_depthStencil                  = {};
    m_depthStencil.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    m_depthStencil.depthTestEnable  = VK_TRUE;
    m_depthStencil.depthWriteEnable = depthWriteEnable ? VK_TRUE : VK_FALSE;
    m_depthStencil.depthCompareOp   = op;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::disableBlending() {
    m_colorBlendAttachment                = {};
    m_colorBlendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                            VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    m_colorBlendAttachment.blendEnable    = VK_FALSE;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::enableAlphaBlending() {
    m_colorBlendAttachment                     = {};
    m_colorBlendAttachment.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    m_colorBlendAttachment.blendEnable         = VK_TRUE;
    m_colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    m_colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    m_colorBlendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
    m_colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    m_colorBlendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::enableAdditiveBlending() {
    m_colorBlendAttachment                     = {};
    m_colorBlendAttachment.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    m_colorBlendAttachment.blendEnable         = VK_TRUE;
    m_colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
    m_colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::enableMaxBlending() {
    m_colorBlendAttachment                     = {};
    m_colorBlendAttachment.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    m_colorBlendAttachment.blendEnable         = VK_TRUE;
    m_colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.colorBlendOp        = VK_BLEND_OP_MAX;
    m_colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.alphaBlendOp        = VK_BLEND_OP_MAX;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::enablePremultipliedAlphaBlending() {
    m_colorBlendAttachment                     = {};
    m_colorBlendAttachment.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                                 VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    m_colorBlendAttachment.blendEnable         = VK_TRUE;
    m_colorBlendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    m_colorBlendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
    m_colorBlendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    m_colorBlendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    m_colorBlendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
    return *this;
}

GraphicsPipelineBuilder& GraphicsPipelineBuilder::setVertexInput(
    const std::vector<VkVertexInputBindingDescription>&   bindings,
    const std::vector<VkVertexInputAttributeDescription>& attributes) {
    m_vertexBindings   = bindings;
    m_vertexAttributes = attributes;
    return *this;
}

VkPipeline GraphicsPipelineBuilder::build(VkDevice device, VkPipelineLayout layout) const {
    VkPipelineVertexInputStateCreateInfo vertexInput{};
    vertexInput.sType                           = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertexInput.vertexBindingDescriptionCount   = static_cast<uint32_t>(m_vertexBindings.size());
    vertexInput.pVertexBindingDescriptions      = m_vertexBindings.empty() ? nullptr : m_vertexBindings.data();
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(m_vertexAttributes.size());
    vertexInput.pVertexAttributeDescriptions    = m_vertexAttributes.empty() ? nullptr : m_vertexAttributes.data();

    VkPipelineViewportStateCreateInfo viewportState{};
    viewportState.sType         = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewportState.viewportCount = 1;
    viewportState.scissorCount  = 1;

    std::vector<VkPipelineColorBlendAttachmentState> blendAttachments(
        m_colorAttachmentFormats.size(), m_colorBlendAttachment);

    VkPipelineColorBlendStateCreateInfo colorBlending{};
    colorBlending.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    colorBlending.logicOpEnable   = VK_FALSE;
    colorBlending.attachmentCount = static_cast<uint32_t>(blendAttachments.size());
    colorBlending.pAttachments    = blendAttachments.empty() ? nullptr : blendAttachments.data();

    const VkDynamicState dynamicStates[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamicState{};
    dynamicState.sType             = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamicState.dynamicStateCount = 2;
    dynamicState.pDynamicStates    = dynamicStates;

    VkPipelineRenderingCreateInfo renderingInfo{};
    renderingInfo.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    renderingInfo.colorAttachmentCount    = static_cast<uint32_t>(m_colorAttachmentFormats.size());
    renderingInfo.pColorAttachmentFormats = m_colorAttachmentFormats.empty() ? nullptr : m_colorAttachmentFormats.data();
    renderingInfo.depthAttachmentFormat   = m_depthFormat;

    VkGraphicsPipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    pipelineInfo.pNext               = &renderingInfo;
    pipelineInfo.stageCount          = static_cast<uint32_t>(m_shaderStages.size());
    pipelineInfo.pStages             = m_shaderStages.data();
    pipelineInfo.pVertexInputState   = &vertexInput;
    pipelineInfo.pInputAssemblyState = &m_inputAssembly;
    pipelineInfo.pViewportState      = &viewportState;
    pipelineInfo.pRasterizationState = &m_rasterizer;
    pipelineInfo.pMultisampleState   = &m_multisampling;
    pipelineInfo.pDepthStencilState  = &m_depthStencil;
    pipelineInfo.pColorBlendState    = &colorBlending;
    pipelineInfo.pDynamicState       = &dynamicState;
    pipelineInfo.layout              = layout;
    pipelineInfo.renderPass          = VK_NULL_HANDLE;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS) {
        log::error("vkCreateGraphicsPipelines failed");
        return VK_NULL_HANDLE;
    }
    return pipeline;
}

} // namespace voxel

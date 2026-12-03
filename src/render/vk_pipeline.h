#pragma once

#include <vulkan/vulkan.h>

#include <string>
#include <vector>

namespace voxel {

VkShaderModule loadShaderModule(VkDevice device, const std::string& spvPath);

class GraphicsPipelineBuilder {
public:
    GraphicsPipelineBuilder();

    GraphicsPipelineBuilder& setShaders(VkShaderModule vertShader, VkShaderModule fragShader);
    GraphicsPipelineBuilder& setInputTopology(VkPrimitiveTopology topology);
    GraphicsPipelineBuilder& setPolygonMode(VkPolygonMode mode);
    GraphicsPipelineBuilder& setCullMode(VkCullModeFlags cullMode, VkFrontFace frontFace);
    GraphicsPipelineBuilder& setColorAttachmentFormat(VkFormat format);
    GraphicsPipelineBuilder& setColorAttachmentFormats(const std::vector<VkFormat>& formats);
    GraphicsPipelineBuilder& setDepthFormat(VkFormat format);
    GraphicsPipelineBuilder& disableDepthTest();
    GraphicsPipelineBuilder& enableDepthTest(bool depthWriteEnable, VkCompareOp op);
    GraphicsPipelineBuilder& disableBlending();
    GraphicsPipelineBuilder& enableAlphaBlending();
    GraphicsPipelineBuilder& enableAdditiveBlending();
    GraphicsPipelineBuilder& enableMaxBlending();
    GraphicsPipelineBuilder& enablePremultipliedAlphaBlending();
    GraphicsPipelineBuilder& setVertexInput(
        const std::vector<VkVertexInputBindingDescription>&   bindings,
        const std::vector<VkVertexInputAttributeDescription>& attributes);

    VkPipeline build(VkDevice device, VkPipelineLayout layout) const;

private:
    std::vector<VkPipelineShaderStageCreateInfo>   m_shaderStages;
    std::vector<VkVertexInputBindingDescription>   m_vertexBindings;
    std::vector<VkVertexInputAttributeDescription> m_vertexAttributes;

    VkPipelineInputAssemblyStateCreateInfo m_inputAssembly{};
    VkPipelineRasterizationStateCreateInfo m_rasterizer{};
    VkPipelineMultisampleStateCreateInfo   m_multisampling{};
    VkPipelineColorBlendAttachmentState    m_colorBlendAttachment{};
    VkPipelineDepthStencilStateCreateInfo  m_depthStencil{};
    std::vector<VkFormat>                  m_colorAttachmentFormats;
    VkFormat                               m_depthFormat           = VK_FORMAT_UNDEFINED;
};

} // namespace voxel

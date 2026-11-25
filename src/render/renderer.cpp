#include "render/renderer.h"
#include "render/vk_pipeline.h"
#include "app/window.h"
#include "core/log.h"

#include <filesystem>

namespace voxel {

namespace {

struct SkyPushConstants {
    glm::vec4 zenithColor;
    glm::vec4 horizonColor;
    glm::vec4 groundColor;
    glm::vec4 params;
};

void transitionImageLayout(VkCommandBuffer     cmd,
                           VkImage             image,
                           VkImageAspectFlags  aspectMask,
                           VkImageLayout       oldLayout,
                           VkImageLayout       newLayout,
                           VkPipelineStageFlags2 srcStage,
                           VkAccessFlags2        srcAccess,
                           VkPipelineStageFlags2 dstStage,
                           VkAccessFlags2        dstAccess) {
    VkImageMemoryBarrier2 barrier{};
    barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
    barrier.srcStageMask                    = srcStage;
    barrier.srcAccessMask                   = srcAccess;
    barrier.dstStageMask                    = dstStage;
    barrier.dstAccessMask                   = dstAccess;
    barrier.oldLayout                       = oldLayout;
    barrier.newLayout                       = newLayout;
    barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
    barrier.image                           = image;
    barrier.subresourceRange.aspectMask     = aspectMask;
    barrier.subresourceRange.baseMipLevel   = 0;
    barrier.subresourceRange.levelCount     = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount     = 1;

    VkDependencyInfo dep{};
    dep.sType                   = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &barrier;

    vkCmdPipelineBarrier2(cmd, &dep);
}

} // namespace

Renderer::~Renderer() {
    shutdown();
}

bool Renderer::init(Window& window, const std::string& shaderDir, bool enableValidation, bool vsync) {
    m_window    = &window;
    m_shaderDir = shaderDir;
    m_vsync     = vsync;

    if (!m_context.init(window.handle(), enableValidation)) {
        return false;
    }

    uint32_t fbWidth  = 0;
    uint32_t fbHeight = 0;
    window.getFramebufferSize(fbWidth, fbHeight);
    if (fbWidth == 0 || fbHeight == 0) {
        fbWidth  = 1280;
        fbHeight = 720;
    }

    if (!m_swapchain.init(m_context, fbWidth, fbHeight, m_vsync)) {
        shutdown();
        return false;
    }

    if (!createFrameSyncObjects() || !createPresentSemaphores() || !createSkyPipeline(m_shaderDir)) {
        shutdown();
        return false;
    }

    return true;
}

void Renderer::shutdown() {
    m_context.waitIdle();
    destroySkyPipeline();
    destroyPresentSemaphores();
    destroyFrameSyncObjects();
    m_swapchain.shutdown();
    m_context.shutdown();
    m_window = nullptr;
}

void Renderer::setVsync(bool enabled) {
    if (m_vsync != enabled) {
        m_vsync          = enabled;
        m_swapchainDirty = true;
    }
}

bool Renderer::createFrameSyncObjects() {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = m_context.graphicsQueueFamily();

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    for (auto& frame : m_frames) {
        if (vkCreateCommandPool(m_context.device(), &poolInfo, nullptr, &frame.commandPool) != VK_SUCCESS) {
            log::error("Failed to create frame command pool");
            return false;
        }

        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool        = frame.commandPool;
        allocInfo.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;

        if (vkAllocateCommandBuffers(m_context.device(), &allocInfo, &frame.commandBuffer) != VK_SUCCESS) {
            log::error("Failed to allocate frame command buffer");
            return false;
        }

        if (vkCreateSemaphore(m_context.device(), &semInfo, nullptr, &frame.imageAvailableSemaphore) != VK_SUCCESS ||
            vkCreateFence(m_context.device(), &fenceInfo, nullptr, &frame.inFlightFence) != VK_SUCCESS) {
            log::error("Failed to create frame synchronization primitives");
            return false;
        }
    }
    return true;
}

void Renderer::destroyFrameSyncObjects() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    for (auto& frame : m_frames) {
        if (frame.inFlightFence != VK_NULL_HANDLE) {
            vkDestroyFence(dev, frame.inFlightFence, nullptr);
            frame.inFlightFence = VK_NULL_HANDLE;
        }
        if (frame.imageAvailableSemaphore != VK_NULL_HANDLE) {
            vkDestroySemaphore(dev, frame.imageAvailableSemaphore, nullptr);
            frame.imageAvailableSemaphore = VK_NULL_HANDLE;
        }
        if (frame.commandPool != VK_NULL_HANDLE) {
            vkDestroyCommandPool(dev, frame.commandPool, nullptr);
            frame.commandPool   = VK_NULL_HANDLE;
            frame.commandBuffer = VK_NULL_HANDLE;
        }
    }
}

bool Renderer::createPresentSemaphores() {
    destroyPresentSemaphores();

    VkSemaphoreCreateInfo semInfo{};
    semInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    m_renderFinishedSemaphores.resize(m_swapchain.imageCount(), VK_NULL_HANDLE);
    for (auto& sem : m_renderFinishedSemaphores) {
        if (vkCreateSemaphore(m_context.device(), &semInfo, nullptr, &sem) != VK_SUCCESS) {
            log::error("Failed to create present semaphore");
            return false;
        }
    }
    return true;
}

void Renderer::destroyPresentSemaphores() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    for (auto& sem : m_renderFinishedSemaphores) {
        if (sem != VK_NULL_HANDLE) {
            vkDestroySemaphore(dev, sem, nullptr);
        }
    }
    m_renderFinishedSemaphores.clear();
}

bool Renderer::createSkyPipeline(const std::string& shaderDir) {
    const std::filesystem::path dir(shaderDir);
    VkShaderModule vert = loadShaderModule(m_context.device(), (dir / "sky.vert.spv").string());
    VkShaderModule frag = loadShaderModule(m_context.device(), (dir / "sky.frag.spv").string());
    if (vert == VK_NULL_HANDLE || frag == VK_NULL_HANDLE) {
        if (vert != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), vert, nullptr);
        if (frag != VK_NULL_HANDLE) vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    pushRange.offset     = 0;
    pushRange.size       = sizeof(SkyPushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType                  = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges    = &pushRange;

    if (vkCreatePipelineLayout(m_context.device(), &layoutInfo, nullptr, &m_skyPipelineLayout) != VK_SUCCESS) {
        log::error("Failed to create sky pipeline layout");
        vkDestroyShaderModule(m_context.device(), vert, nullptr);
        vkDestroyShaderModule(m_context.device(), frag, nullptr);
        return false;
    }

    GraphicsPipelineBuilder builder;
    m_skyPipeline = builder
        .setShaders(vert, frag)
        .setInputTopology(VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
        .setPolygonMode(VK_POLYGON_MODE_FILL)
        .setCullMode(VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE)
        .setColorAttachmentFormat(m_swapchain.colorFormat())
        .setDepthFormat(m_swapchain.depthFormat())
        .disableDepthTest()
        .disableBlending()
        .build(m_context.device(), m_skyPipelineLayout);

    vkDestroyShaderModule(m_context.device(), vert, nullptr);
    vkDestroyShaderModule(m_context.device(), frag, nullptr);

    return m_skyPipeline != VK_NULL_HANDLE;
}

void Renderer::destroySkyPipeline() {
    VkDevice dev = m_context.device();
    if (dev == VK_NULL_HANDLE) return;

    if (m_skyPipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(dev, m_skyPipeline, nullptr);
        m_skyPipeline = VK_NULL_HANDLE;
    }
    if (m_skyPipelineLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(dev, m_skyPipelineLayout, nullptr);
        m_skyPipelineLayout = VK_NULL_HANDLE;
    }
}

bool Renderer::handleSwapchainRecreate() {
    uint32_t width  = 0;
    uint32_t height = 0;
    m_window->getFramebufferSize(width, height);
    while (width == 0 || height == 0) {
        if (m_window->shouldClose()) {
            return false;
        }
        m_window->waitEvents();
        m_window->getFramebufferSize(width, height);
    }

    if (!m_swapchain.recreate(m_context, width, height, m_vsync)) {
        return false;
    }
    if (!createPresentSemaphores()) {
        return false;
    }
    m_swapchainDirty = false;
    return true;
}

bool Renderer::renderFrame(float elapsedSeconds,
                           const SkySettings& sky,
                           const std::function<void(VkCommandBuffer)>& overlayDraw) {
    if (m_window->consumeResizedFlag() || m_swapchainDirty) {
        if (!handleSwapchainRecreate()) {
            return false;
        }
    }

    FrameData& frame = m_frames[m_currentFrame];
    VkDevice   dev   = m_context.device();

    if (vkWaitForFences(dev, 1, &frame.inFlightFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS) {
        log::error("vkWaitForFences failed");
        return false;
    }

    uint32_t imageIndex = 0;
    VkResult acquireRes = vkAcquireNextImageKHR(
        dev, m_swapchain.swapchain(), UINT64_MAX,
        frame.imageAvailableSemaphore, VK_NULL_HANDLE, &imageIndex);

    if (acquireRes == VK_ERROR_OUT_OF_DATE_KHR) {
        m_swapchainDirty = true;
        return true;
    }
    if (acquireRes != VK_SUCCESS && acquireRes != VK_SUBOPTIMAL_KHR) {
        log::error("vkAcquireNextImageKHR failed (%d)", static_cast<int>(acquireRes));
        return false;
    }

    vkResetFences(dev, 1, &frame.inFlightFence);
    vkResetCommandBuffer(frame.commandBuffer, 0);

    VkCommandBuffer cmd = frame.commandBuffer;
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    // Transition swapchain image & depth image for rendering
    transitionImageLayout(
        cmd, m_swapchain.image(imageIndex), VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);

    transitionImageLayout(
        cmd, m_swapchain.depthImage(), VK_IMAGE_ASPECT_DEPTH_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, 0,
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);

    VkRenderingAttachmentInfo colorAttachment{};
    colorAttachment.sType              = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colorAttachment.imageView          = m_swapchain.imageView(imageIndex);
    colorAttachment.imageLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp             = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp            = VK_ATTACHMENT_STORE_OP_STORE;
    colorAttachment.clearValue.color   = { { 0.05f, 0.07f, 0.12f, 1.0f } };

    VkRenderingAttachmentInfo depthAttachment{};
    depthAttachment.sType                         = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depthAttachment.imageView                     = m_swapchain.depthImageView();
    depthAttachment.imageLayout                   = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp                        = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp                       = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.clearValue.depthStencil       = { 1.0f, 0 };

    VkRenderingInfo renderingInfo{};
    renderingInfo.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    renderingInfo.renderArea.offset    = { 0, 0 };
    renderingInfo.renderArea.extent    = m_swapchain.extent();
    renderingInfo.layerCount           = 1;
    renderingInfo.colorAttachmentCount = 1;
    renderingInfo.pColorAttachments    = &colorAttachment;
    renderingInfo.pDepthAttachment     = &depthAttachment;

    vkCmdBeginRendering(cmd, &renderingInfo);

    VkViewport viewport{};
    viewport.x        = 0.0f;
    viewport.y        = 0.0f;
    viewport.width    = static_cast<float>(m_swapchain.extent().width);
    viewport.height   = static_cast<float>(m_swapchain.extent().height);
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.offset = { 0, 0 };
    scissor.extent = m_swapchain.extent();
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    // Draw full-screen sky gradient triangle
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_skyPipeline);
    SkyPushConstants pc{};
    pc.zenithColor  = sky.zenithColor;
    pc.horizonColor = sky.horizonColor;
    pc.groundColor  = sky.groundColor;
    pc.params       = { sky.horizonSharpness, elapsedSeconds, 0.0f, 0.0f };
    vkCmdPushConstants(cmd, m_skyPipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT,
                       0, sizeof(SkyPushConstants), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);

    m_stats.drawCalls = 1;
    m_stats.triangles = 1;

    // Draw ImGui overlay inside the active Dynamic Rendering pass
    if (overlayDraw) {
        overlayDraw(cmd);
    }

    vkCmdEndRendering(cmd);

    // Transition swapchain image for presentation
    transitionImageLayout(
        cmd, m_swapchain.image(imageIndex), VK_IMAGE_ASPECT_COLOR_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0);

    vkEndCommandBuffer(cmd);

    VkSemaphoreSubmitInfo waitSem{};
    waitSem.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    waitSem.semaphore = frame.imageAvailableSemaphore;
    waitSem.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkCommandBufferSubmitInfo cmdSubmit{};
    cmdSubmit.sType         = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
    cmdSubmit.commandBuffer = cmd;

    VkSemaphore renderFinished = m_renderFinishedSemaphores[imageIndex];
    VkSemaphoreSubmitInfo signalSem{};
    signalSem.sType     = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
    signalSem.semaphore = renderFinished;
    signalSem.stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;

    VkSubmitInfo2 submitInfo{};
    submitInfo.sType                    = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
    submitInfo.waitSemaphoreInfoCount   = 1;
    submitInfo.pWaitSemaphoreInfos      = &waitSem;
    submitInfo.commandBufferInfoCount   = 1;
    submitInfo.pCommandBufferInfos      = &cmdSubmit;
    submitInfo.signalSemaphoreInfoCount = 1;
    submitInfo.pSignalSemaphoreInfos    = &signalSem;

    if (vkQueueSubmit2(m_context.graphicsQueue(), 1, &submitInfo, frame.inFlightFence) != VK_SUCCESS) {
        log::error("vkQueueSubmit2 failed");
        return false;
    }

    VkSwapchainKHR swapchains[] = { m_swapchain.swapchain() };
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores    = &renderFinished;
    presentInfo.swapchainCount     = 1;
    presentInfo.pSwapchains        = swapchains;
    presentInfo.pImageIndices      = &imageIndex;

    VkResult presentRes = vkQueuePresentKHR(m_context.graphicsQueue(), &presentInfo);
    if (presentRes == VK_ERROR_OUT_OF_DATE_KHR || presentRes == VK_SUBOPTIMAL_KHR) {
        m_swapchainDirty = true;
    } else if (presentRes != VK_SUCCESS) {
        log::error("vkQueuePresentKHR failed (%d)", static_cast<int>(presentRes));
        return false;
    }

    m_currentFrame = (m_currentFrame + 1) % MAX_FRAMES_IN_FLIGHT;
    m_stats.frameIndex++;
    return true;
}

} // namespace voxel

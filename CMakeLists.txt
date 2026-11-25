cmake_minimum_required(VERSION 3.25)
project(voxel_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Dependencies
find_package(Vulkan REQUIRED COMPONENTS glslc)
find_package(glfw3 CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(vk-bootstrap CONFIG REQUIRED)
find_package(VulkanMemoryAllocator CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)
find_path(STB_INCLUDE_DIRS "stb_image.h" REQUIRED)

# GLSL -> SPIR-V shader compilation
set(SHADER_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/shaders")
set(SHADER_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
file(MAKE_DIRECTORY "${SHADER_OUT_DIR}")

set(SHADER_SOURCES
    "${SHADER_SRC_DIR}/sky.vert"
    "${SHADER_SRC_DIR}/sky.frag"
)

set(SHADER_SPV_OUTPUTS "")
foreach(SHADER_FILE ${SHADER_SOURCES})
    get_filename_component(SHADER_NAME "${SHADER_FILE}" NAME)
    set(SPV_FILE "${SHADER_OUT_DIR}/${SHADER_NAME}.spv")
    add_custom_command(
        OUTPUT "${SPV_FILE}"
        COMMAND Vulkan::glslc
            --target-env=vulkan1.3
            $<IF:$<CONFIG:Debug>,-g,-O>
            "${SHADER_FILE}"
            -o "${SPV_FILE}"
        DEPENDS "${SHADER_FILE}"
        COMMENT "Compiling GLSL shader: ${SHADER_NAME}"
        VERBATIM
    )
    list(APPEND SHADER_SPV_OUTPUTS "${SPV_FILE}")
endforeach()

add_custom_target(compile_shaders ALL DEPENDS ${SHADER_SPV_OUTPUTS})

# Engine executable
add_executable(voxel_engine
    src/main.cpp
    src/app/window.cpp
    src/app/application.cpp
    src/render/vk_context.cpp
    src/render/vk_swapchain.cpp
    src/render/vk_pipeline.cpp
    src/render/renderer.cpp
    src/ui/debug_ui.cpp
)

add_dependencies(voxel_engine compile_shaders)

target_include_directories(voxel_engine PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${STB_INCLUDE_DIRS}"
)

target_link_libraries(voxel_engine PRIVATE
    Vulkan::Vulkan
    glfw
    glm::glm
    vk-bootstrap::vk-bootstrap
    GPUOpen::VulkanMemoryAllocator
    imgui::imgui
    miniz::miniz
)

target_compile_definitions(voxel_engine PRIVATE
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_ENABLE_EXPERIMENTAL
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    VOXEL_SHADER_DIR="${SHADER_OUT_DIR}"
)

if(MSVC)
    target_compile_options(voxel_engine PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(voxel_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()

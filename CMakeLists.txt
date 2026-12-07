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
    "${SHADER_SRC_DIR}/voxel.vert"
    "${SHADER_SRC_DIR}/voxel_oit_alpha.vert"
    "${SHADER_SRC_DIR}/voxel_opaque.frag"
    "${SHADER_SRC_DIR}/voxel_water.frag"
    "${SHADER_SRC_DIR}/oit_depth_bounds.frag"
    "${SHADER_SRC_DIR}/oit_transmittance.frag"
    "${SHADER_SRC_DIR}/oit_accumulate.frag"
    "${SHADER_SRC_DIR}/oit_composite.vert"
    "${SHADER_SRC_DIR}/oit_composite.frag"
    "${SHADER_SRC_DIR}/debug_line.vert"
    "${SHADER_SRC_DIR}/debug_line.frag"
    "${SHADER_SRC_DIR}/held_item.vert"
    "${SHADER_SRC_DIR}/held_item.frag"
    "${SHADER_SRC_DIR}/ghost_voxel.vert"
    "${SHADER_SRC_DIR}/ghost_voxel.frag"
    "${SHADER_SRC_DIR}/cull_chunks.comp"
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
    src/app/camera.cpp
    src/app/application.cpp
    src/jobs/thread_pool.cpp
    src/io/codec_registry.cpp
    src/io/nbt.cpp
    src/io/mc_anvil_codec.cpp
    src/io/native_region_codec.cpp
    src/io/sc_block_map.cpp
    src/io/sc_project_xml.cpp
    src/io/sc_region.cpp
    src/io/sc_world_codec.cpp
    src/io/world_persistence.cpp
    src/io/blueprint_codec.cpp
    src/io/schematic_codec.cpp
    src/assets/mini_json.cpp
    src/assets/zip_reader.cpp
    src/assets/pack_archive.cpp
    src/assets/block_registry.cpp
    src/assets/item_registry.cpp
    src/assets/mc_block_catalog.cpp
    src/assets/texture_pack.cpp
    src/assets/resource_pack_manager.cpp
    src/voxel/block_model.cpp
    src/voxel/chunk.cpp
    src/voxel/chunk_mesher.cpp
    src/voxel/edit_history.cpp
    src/voxel/editor/block_mask.cpp
    src/voxel/editor/block_palette.cpp
    src/voxel/editor/symmetry.cpp
    src/voxel/editor/voxel_selection.cpp
    src/voxel/editor/transform_gizmo.cpp
    src/voxel/editor/select_tools.cpp
    src/voxel/editor/region_ops.cpp
    src/voxel/editor/voxel_buffer.cpp
    src/voxel/editor/paste_tool.cpp
    src/voxel/editor/shape_tool.cpp
    src/voxel/editor/spline_tool.cpp
    src/voxel/editor/extrude_tool.cpp
    src/voxel/editor/advanced_brushes.cpp
    src/voxel/editor/sculpt_brush_tool.cpp
    src/voxel/editor/editor_session.cpp
    src/voxel/landscape_editor.cpp
    src/voxel/player_controller.cpp
    src/voxel/raycast.cpp
    src/voxel/terrain_gen.cpp
    src/voxel/world.cpp
    src/render/vk_context.cpp
    src/render/vk_swapchain.cpp
    src/render/vk_buffer.cpp
    src/render/vk_pipeline.cpp
    src/render/gpu_chunk_pool.cpp
    src/render/held_item_mesh.cpp
    src/render/icon_atlas.cpp
    src/render/texture_array.cpp
    src/render/renderer.cpp
    src/ui/debug_ui.cpp
    src/ui/editor_ui.cpp
    src/ui/hud_ui.cpp
)

add_dependencies(voxel_engine compile_shaders)

target_include_directories(voxel_engine PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/external"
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
if(WIN32)
    target_sources(voxel_engine PRIVATE assets/voxblock_engine.rc)
    target_link_libraries(voxel_engine PRIVATE shell32)
endif()

target_compile_definitions(voxel_engine PRIVATE
    GLM_FORCE_RADIANS
    GLM_FORCE_DEPTH_ZERO_TO_ONE
    GLM_ENABLE_EXPERIMENTAL
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    VOXEL_SHADER_DIR="${SHADER_OUT_DIR}"
)

if(MSVC)
    # Use /source-charset:utf-8 instead of /utf-8 so MSVC /showIncludes output
    # stays in the same codepage CMake probed for Ninja header dependency tracking.
    target_compile_options(voxel_engine PRIVATE /W4 /permissive- /source-charset:utf-8)
else()
    target_compile_options(voxel_engine PRIVATE -Wall -Wextra -Wpedantic)
endif()

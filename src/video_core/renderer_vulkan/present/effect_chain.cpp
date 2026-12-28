// SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <ctime>
#include <map>
#include <optional>
#include <set>

#include <stb_image.h>
#include <stb_image_resize.h>

#include "common/fs/file.h"
#include "common/logging.h"
#include "common/scope_exit.h"
#include "video_core/effects/effect_library.h"
#include "video_core/host_shaders/effect_hud_frag_spv.h"
#include "video_core/host_shaders/effect_hud_vert_spv.h"
#include "video_core/host_shaders/effect_input_frag_spv.h"
#include "video_core/host_shaders/effect_input_vert_spv.h"
#include "video_core/renderer_vulkan/present/effect_chain.h"
#include "video_core/renderer_vulkan/present/neural_rendering.h"
#include "video_core/renderer_vulkan/present/ray_tracing.h"
#include "video_core/renderer_vulkan/present/util.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"

namespace Vulkan {

using namespace VideoCore::Effects;

namespace {

constexpr VkFormat COLOR_FORMAT = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat COLOR_FORMAT_SRGB = VK_FORMAT_R8G8B8A8_SRGB;
constexpr VkFormat DEPTH_FORMAT = VK_FORMAT_R32_SFLOAT;
constexpr u32 TIMING_SLOTS = 8;
constexpr u32 TIMING_INTERVAL = 30;
constexpr u32 MAX_TEXTURE_SIZE = 16384;
constexpr VkDeviceSize MAX_UNIFORM_SIZE = 65536;

constexpr VkPipelineStageFlags EFFECT_STAGES =
    VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT |
    VK_PIPELINE_STAGE_TRANSFER_BIT;

VkFormat ConvertFormat(fx::texture_format format) {
    switch (format) {
    case fx::texture_format::r8:
        return VK_FORMAT_R8_UNORM;
    case fx::texture_format::r16f:
        return VK_FORMAT_R16_SFLOAT;
    case fx::texture_format::r16:
        return VK_FORMAT_R16_UNORM;
    case fx::texture_format::r32f:
        return VK_FORMAT_R32_SFLOAT;
    case fx::texture_format::r32u:
        return VK_FORMAT_R32_UINT;
    case fx::texture_format::r32i:
        return VK_FORMAT_R32_SINT;
    case fx::texture_format::rg8:
        return VK_FORMAT_R8G8_UNORM;
    case fx::texture_format::rg16f:
        return VK_FORMAT_R16G16_SFLOAT;
    case fx::texture_format::rg16:
        return VK_FORMAT_R16G16_UNORM;
    case fx::texture_format::rg32f:
        return VK_FORMAT_R32G32_SFLOAT;
    case fx::texture_format::rgba16f:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    case fx::texture_format::rgba16:
        return VK_FORMAT_R16G16B16A16_UNORM;
    case fx::texture_format::rgba32f:
        return VK_FORMAT_R32G32B32A32_SFLOAT;
    case fx::texture_format::rgba32u:
        return VK_FORMAT_R32G32B32A32_UINT;
    case fx::texture_format::rgba32i:
        return VK_FORMAT_R32G32B32A32_SINT;
    case fx::texture_format::rgb10a2:
        return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case fx::texture_format::rg11b10f:
        return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case fx::texture_format::rgba8:
    case fx::texture_format::unknown:
    default:
        return VK_FORMAT_R8G8B8A8_UNORM;
    }
}

bool IsIntegerFormat(VkFormat format) {
    switch (format) {
    case VK_FORMAT_R32_UINT:
    case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32G32B32A32_UINT:
    case VK_FORMAT_R32G32B32A32_SINT:
        return true;
    default:
        return false;
    }
}

VkBlendFactor ConvertBlendFactor(fx::blend_factor factor) {
    switch (factor) {
    case fx::blend_factor::zero:
        return VK_BLEND_FACTOR_ZERO;
    case fx::blend_factor::source_color:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case fx::blend_factor::one_minus_source_color:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case fx::blend_factor::dest_color:
        return VK_BLEND_FACTOR_DST_COLOR;
    case fx::blend_factor::one_minus_dest_color:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case fx::blend_factor::source_alpha:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case fx::blend_factor::one_minus_source_alpha:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case fx::blend_factor::dest_alpha:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case fx::blend_factor::one_minus_dest_alpha:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case fx::blend_factor::one:
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp ConvertBlendOp(fx::blend_op op) {
    switch (op) {
    case fx::blend_op::subtract:
        return VK_BLEND_OP_SUBTRACT;
    case fx::blend_op::reverse_subtract:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
    case fx::blend_op::min:
        return VK_BLEND_OP_MIN;
    case fx::blend_op::max:
        return VK_BLEND_OP_MAX;
    case fx::blend_op::add:
    default:
        return VK_BLEND_OP_ADD;
    }
}

VkStencilOp ConvertStencilOp(fx::stencil_op op) {
    switch (op) {
    case fx::stencil_op::zero:
        return VK_STENCIL_OP_ZERO;
    case fx::stencil_op::replace:
        return VK_STENCIL_OP_REPLACE;
    case fx::stencil_op::increment_saturate:
        return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case fx::stencil_op::decrement_saturate:
        return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case fx::stencil_op::invert:
        return VK_STENCIL_OP_INVERT;
    case fx::stencil_op::increment:
        return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case fx::stencil_op::decrement:
        return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    case fx::stencil_op::keep:
    default:
        return VK_STENCIL_OP_KEEP;
    }
}

VkSamplerAddressMode ConvertAddressMode(fx::texture_address_mode mode) {
    switch (mode) {
    case fx::texture_address_mode::wrap:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case fx::texture_address_mode::mirror:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case fx::texture_address_mode::border:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case fx::texture_address_mode::clamp:
    default:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

VkPrimitiveTopology ConvertTopology(fx::primitive_topology topology) {
    // Both enumerations list points, lines, line strips, triangles and triangle strips.
    return static_cast<VkPrimitiveTopology>(static_cast<u32>(topology) - 1);
}

void MemoryBarrier(vk::CommandBuffer cmdbuf, VkPipelineStageFlags src_stage = EFFECT_STAGES,
                   VkPipelineStageFlags dst_stage = EFFECT_STAGES) {
    static constexpr VkMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };
    cmdbuf.PipelineBarrier(src_stage, dst_stage, 0, barrier);
}

VkImageSubresourceRange ColorRange(u32 level = 0, u32 levels = 1) {
    return {
        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        .baseMipLevel = level,
        .levelCount = levels,
        .baseArrayLayer = 0,
        .layerCount = 1,
    };
}

/// Fills the smaller levels of an image from its first one.
void GenerateMipmaps(vk::CommandBuffer cmdbuf, VkImage image, VkExtent3D extent, u32 levels) {
    const auto size = [&](u32 level) {
        return VkOffset3D{static_cast<s32>((std::max)(extent.width >> level, 1u)),
                          static_cast<s32>((std::max)(extent.height >> level, 1u)),
                          static_cast<s32>((std::max)(extent.depth >> level, 1u))};
    };
    for (u32 level = 1; level < levels; ++level) {
        const VkImageBlit blit{
            .srcSubresource{VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1},
            .srcOffsets{{}, size(level - 1)},
            .dstSubresource{VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1},
            .dstOffsets{{}, size(level)},
        };
        cmdbuf.BlitImage(image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_GENERAL, blit,
                         VK_FILTER_LINEAR);
        MemoryBarrier(cmdbuf);
    }
}

struct Texture {
    vk::Image image;
    VkFormat format{};
    VkExtent3D extent{};
    u32 levels{1};
    vk::ImageView sampled;
    vk::ImageView sampled_srgb;
    vk::ImageView target;
    vk::ImageView target_srgb;
    std::vector<vk::ImageView> storage;
};

struct TextureRequest {
    fx::texture_desc desc;
    bool render_target{};
    bool storage{};
    std::vector<u8> pixels; ///< RGBA8, read from a picture file
};

struct Pass {
    vk::PipelineLayout layout;
    vk::Pipeline pipeline;
    vk::RenderPass render_pass;
    vk::Framebuffer framebuffer;
    VkDescriptorSet uniform_set{};
    VkDescriptorSet sampler_set{};
    VkDescriptorSet storage_set{};
    VkExtent2D extent{};
    u32 num_vertices{};
    u32 num_clears{};
    std::array<u32, 3> dispatch{};
    bool compute{};
    bool writes_back_buffer{};
    bool neural{};         ///< The shader only runs when the neural network cannot
    bool rays{};           ///< The shader only runs when rays cannot be traced
    bool reconstruction{}; ///< The shader only runs when Ray Reconstruction does not
    std::vector<Texture*> mipmaps;
};

struct Technique {
    TechniqueId id;
    std::vector<Pass> passes;
    bool uses_stencil{};
};

struct Effect {
    std::shared_ptr<const CompiledEffect> compiled;
    vk::Buffer uniform_buffer;
    std::vector<u8> uniform_data;
    struct Animated {
        const fx::uniform* uniform;
        std::string source;
        std::array<double, 2> state{};
    };
    std::vector<Animated> animated;
};

} // Anonymous namespace

/// Everything that can be prepared away from the render thread.
struct EffectChain::Request {
    u64 revision{};
    VkExtent2D extent{};
    std::vector<std::shared_ptr<const CompiledEffect>> effects;
    std::map<std::string, TextureRequest> textures;
    std::vector<TechniqueId> techniques;
    std::string messages;
};

struct EffectChain::Resources {
    VkExtent2D extent{};
    u64 value_revision{};
    std::map<std::string, Texture> textures;
    std::vector<vk::Sampler> samplers;
    Texture color;      ///< The picture being worked on
    Texture color_copy; ///< What the effects read as the back buffer
    Texture depth;
    Texture empty;
    vk::Image stencil;
    vk::ImageView stencil_view;
    bool uses_depth{};
    bool has_depth{};
    bool depth_drawn{};
    /// Moves screen position and depth, as the effects see them, to the previous picture.
    Matrix reprojection{};
    bool has_reprojection{};
    float frame_milliseconds{};
    std::array<double, TIMING_SLOTS> triangle_milliseconds{};
    PictureId last_picture{};
    u64 last_revision{}; ///< Of the values that were used for it

    vk::DescriptorSetLayout input_set_layout;
    vk::PipelineLayout input_layout;
    vk::DescriptorPool input_pool;
    vk::DescriptorSets input_sets;
    vk::Sampler input_sampler;
    vk::ShaderModule input_vertex;
    vk::ShaderModule input_fragment;
    struct Input {
        vk::RenderPass render_pass;
        vk::Framebuffer framebuffer;
        vk::Pipeline pipeline;
    };
    vk::DescriptorSetLayout hud_set_layout;
    vk::PipelineLayout hud_layout;
    vk::DescriptorPool hud_pool;
    vk::DescriptorSets hud_sets; ///< Two for each slot
    vk::ShaderModule hud_vertex;
    vk::ShaderModule hud_fragment;
    vk::Pipeline hud_pipeline; ///< For the render pass of the color input
    Input color_input;
    Input depth_input;
    std::array<u64, TIMING_SLOTS> input_ticks{};

    std::optional<NeuralFrame> neural;
    size_t neural_effect{};
    bool neural_reset{true};
    bool neural_skipped{}; ///< This picture uses what the network changed in the last one
    std::optional<SceneCamera> neural_camera; ///< Of the last picture that the network saw
    Matrix neural_reprojection{};             ///< Like the other one, but to that picture
    bool neural_error_reported{};

    std::optional<RayTracer> tracer;
    size_t ray_effect{};
    std::optional<RayConstants> ray_constants;
    std::optional<ReconstructionFrame> reconstruction;
    bool reconstruction_active{};
    bool reconstruction_reset{true};
    bool reconstruction_error_reported{};

    vk::DescriptorPool descriptor_pool;
    std::vector<vk::DescriptorSets> descriptor_sets;
    std::vector<vk::DescriptorSetLayout> set_layouts;
    std::vector<vk::ShaderModule> shader_modules;
    std::vector<Effect> effects;
    std::vector<Technique> techniques;

    vk::QueryPool query_pool;
    std::array<bool, TIMING_SLOTS> queries_written{};
    std::vector<double> timing_sums;
    u32 timing_samples{};
};

namespace {

/// Checks the files of the preset and loads pictures. Runs on its own thread.
void LoadTexture(const fx::texture& info, const EffectLibrary& library, TextureRequest& request,
                 std::string& messages) {
    const auto source = AnnotationString(info.annotations, "source");
    if (source.empty()) {
        return;
    }
    if (info.type != fx::texture_type::texture_2d ||
        ConvertFormat(info.format) != VK_FORMAT_R8G8B8A8_UNORM) {
        messages += "warning: " + source + " is only supported as a flat RGBA8 texture\n";
        return;
    }
    const auto path = library.FindTexture(source);
    const Common::FS::IOFile file{path, Common::FS::FileAccessMode::Read,
                                  Common::FS::FileType::BinaryFile};
    std::vector<u8> data(file.IsOpen() ? file.GetSize() : 0);
    if (data.empty() || file.Read(data) != data.size()) {
        messages += "error: the texture " + source + " is missing from the textures folder\n";
        return;
    }
    int width{}, height{}, channels{};
    stbi_uc* const pixels = stbi_load_from_memory(data.data(), static_cast<int>(data.size()),
                                                  &width, &height, &channels, 4);
    if (!pixels) {
        messages += "error: the texture " + source + " cannot be read\n";
        return;
    }
    SCOPE_EXIT {
        stbi_image_free(pixels);
    };
    std::vector<u8> result(static_cast<size_t>(info.width) * info.height * 4);
    if (width == static_cast<int>(info.width) && height == static_cast<int>(info.height)) {
        std::copy_n(pixels, result.size(), result.begin());
    } else if (!stbir_resize_uint8(pixels, width, height, 0, result.data(),
                                   static_cast<int>(info.width), static_cast<int>(info.height), 0,
                                   4)) {
        return;
    }
    request.pixels = std::move(result);
}

bool SameTexture(const fx::texture_desc& a, const fx::texture_desc& b) {
    return a.width == b.width && a.height == b.height && a.depth == b.depth &&
           a.levels == b.levels && a.type == b.type && a.format == b.format;
}

/// The pass of an effect that is replaced by the neural network, and the textures it works on.
constexpr const char* NEURAL_PASS = "RL_NeuralRendering";
/// The same for ray tracing.
constexpr const char* RAY_PASS = "RL_RayTracing";
constexpr const char* RECONSTRUCTION_PASS = "RL_RayReconstruction";

/// Reads the value of a uniform by its name.
template <typename T>
T ReadUniform(const Effect& effect, const char* name, T fallback) {
    const auto& uniforms = effect.compiled->module.uniforms;
    const auto it = std::ranges::find(uniforms, name, &fx::uniform::name);
    if (it != uniforms.end() && it->offset + sizeof(T) <= effect.uniform_data.size()) {
        std::memcpy(&fallback, effect.uniform_data.data() + it->offset, sizeof(T));
    }
    return fallback;
}

/// Moves a point of the picture, as effects see it, to the screen of another camera.
std::optional<Matrix> ReprojectionTo(const SceneDepth& depth, const SceneCamera& other) {
    auto matrix = depth.camera->ScreenTo(other);
    if (!matrix) {
        return std::nullopt;
    }
    if (!depth.reversed) {
        constexpr Matrix reverse{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 1, 0, 0, 0, 1};
        matrix = Multiply(Multiply(reverse, *matrix), reverse);
    }
    const double width = depth.shown[0];
    const double height = depth.shown[1];
    const Matrix to_scene{1 / width, 0, 0, 0, 0, 1 / height, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const Matrix to_picture{width, 0, 0, 0, 0, height, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    return Multiply(Multiply(to_picture, *matrix), to_scene);
}

} // Anonymous namespace

EffectChain::EffectChain(const Device& device_, MemoryAllocator& allocator_, Scheduler& scheduler_,
                         EffectLibrary& library_)
    : device{device_}, allocator{allocator_}, scheduler{scheduler_}, library{library_},
      start_time{std::chrono::steady_clock::now()}, last_time{start_time} {}

EffectChain::~EffectChain() {
    if (resources) {
        scheduler.Finish();
    }
}

void EffectChain::SetNeuralBackend(std::unique_ptr<NeuralBackend> backend) {
    scheduler.Finish();
    neural = std::move(backend);
}

void EffectChain::SetReconstructionBackend(std::unique_ptr<ReconstructionBackend> backend) {
    scheduler.Finish();
    reconstruction = std::move(backend);
}

void EffectChain::ReleaseResources() {
    if (!resources) {
        return;
    }
    scheduler.Finish();
    if (neural) {
        neural->Release();
    }
    if (reconstruction) {
        reconstruction->Release();
    }
    resources.reset();
}

void EffectChain::Update(VkExtent2D extent, bool wait) {
    const u64 revision = library.StructureRevision();
    const bool outdated = revision != requested_revision ||
                          extent.width != requested_extent.width ||
                          extent.height != requested_extent.height;
    if (outdated && (!pending.valid() || wait)) {
        if (pending.valid()) {
            pending.wait();
        }
        requested_revision = revision;
        requested_extent = extent;
        const u32 vendor_id = device.GetPhysical().GetProperties().vendorID;
        const u32 device_id = device.GetPhysical().GetProperties().deviceID;
        pending = std::async(std::launch::async, [this, revision, extent, vendor_id, device_id] {
            auto request = std::make_unique<Request>();
            request->revision = revision;
            request->extent = extent;
            try {
                Prepare(*request, vendor_id, device_id);
            } catch (const std::exception& exception) {
                request->techniques.clear();
                request->messages += std::string{"error: "} + exception.what() + '\n';
            }
            return request;
        });
    }
    if (!pending.valid() ||
        (!wait && pending.wait_for(std::chrono::seconds{0}) != std::future_status::ready)) {
        return;
    }
    const auto request = pending.get();
    ReleaseResources();
    if (!request->messages.empty()) {
        LOG_WARNING(Render_Vulkan, "Effects:\n{}", request->messages);
    }
    library.ReportMessages(request->messages);
    library.ReportTimings({});
    if (request->techniques.empty()) {
        return;
    }
    try {
        resources = Build(*request);
    } catch (const std::exception& exception) {
        LOG_ERROR(Render_Vulkan, "Could not create the effects: {}", exception.what());
        library.ReportMessages(request->messages +
                               "error: the graphics driver refused the effects (" +
                               exception.what() + ")\n");
        resources.reset();
    }
}

void EffectChain::Prepare(Request& request, u32 vendor_id, u32 device_id) const {
    const VkExtent2D extent = request.extent;
    const Preset preset = library.GetPreset();
    std::map<std::string, bool> checked;
    for (const auto& id : preset.techniques) {
        auto [it, inserted] = checked.try_emplace(id.file, false);
        if (inserted) {
            const auto path = library.FindFile(id.file);
            if (!path) {
                request.messages += "error: " + id.file + " is not installed\n";
                continue;
            }
            auto options = library.OptionsFor(preset, id.file);
            options.width = extent.width;
            options.height = extent.height;
            options.vendor_id = vendor_id;
            options.device_id = device_id;
            auto effect = CompileEffect(*path, options);
            request.messages += effect->messages;
            it->second = effect->valid;
            if (effect->valid) {
                request.effects.push_back(std::move(effect));
            }
        }
        if (it->second) {
            request.techniques.push_back(id);
        }
    }
    for (const auto& effect : request.effects) {
        for (const auto& info : effect->module.textures) {
            if (!info.semantic.empty()) {
                continue;
            }
            auto [it, inserted] = request.textures.try_emplace(info.unique_name);
            auto& texture = it->second;
            if (inserted) {
                texture.desc = info;
                try {
                    LoadTexture(info, library, texture, request.messages);
                } catch (const std::exception& exception) {
                    request.messages +=
                        "error: a texture of " + effect->file_name + ": " + exception.what() + '\n';
                }
            } else if (!SameTexture(texture.desc, info)) {
                request.messages += "warning: " + effect->file_name +
                                    " wants a different size or format for the shared "
                                    "texture " +
                                    info.unique_name + '\n';
            }
            texture.render_target |= info.render_target;
            texture.storage |= info.storage_access;
        }
    }
}

std::unique_ptr<EffectChain::Resources> EffectChain::Build(const Request& request) {
    auto result = std::make_unique<Resources>();
    auto& r = *result;
    const auto& logical = device.GetLogical();
    r.extent = request.extent;

    const auto create_view = [&](VkImage image, VkImageViewType type, VkFormat format,
                                 VkImageSubresourceRange range, VkImageUsageFlags usage) {
        const VkImageViewUsageCreateInfo usage_ci{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO,
            .pNext = nullptr,
            .usage = usage,
        };
        return logical.CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = &usage_ci,
            .flags = 0,
            .image = image,
            .viewType = type,
            .format = format,
            .components{},
            .subresourceRange = range,
        });
    };

    std::vector<Texture*> new_textures;
    const auto create_texture = [&](Texture& texture, const fx::texture_desc& desc, VkFormat format,
                                    bool render_target, bool storage) {
        const bool is_3d = desc.type == fx::texture_type::texture_3d;
        texture.format = format;
        texture.extent = {std::clamp(desc.width, 1u, MAX_TEXTURE_SIZE),
                          std::clamp(desc.height, 1u, MAX_TEXTURE_SIZE),
                          is_3d ? (std::max<u32>)(desc.depth, 1) : 1u};
        const u32 largest =
            (std::max)({texture.extent.width, texture.extent.height, texture.extent.depth});
        texture.levels = std::clamp<u32>(desc.levels, 1, static_cast<u32>(std::bit_width(largest)));

        const bool has_srgb = format == COLOR_FORMAT;
        VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                  VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        const VkImageUsageFlags target_usage =
            render_target ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : 0;
        usage |= target_usage | (storage ? VK_IMAGE_USAGE_STORAGE_BIT : 0);
        texture.image = allocator.CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = has_srgb ? VkImageCreateFlags{VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
                                                   VK_IMAGE_CREATE_EXTENDED_USAGE_BIT}
                              : 0,
            .imageType = desc.type == fx::texture_type::texture_1d   ? VK_IMAGE_TYPE_1D
                         : desc.type == fx::texture_type::texture_3d ? VK_IMAGE_TYPE_3D
                                                                     : VK_IMAGE_TYPE_2D,
            .format = format,
            .extent = texture.extent,
            .mipLevels = texture.levels,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = usage,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
        const VkImageViewType type = desc.type == fx::texture_type::texture_1d
                                         ? VK_IMAGE_VIEW_TYPE_1D
                                     : is_3d ? VK_IMAGE_VIEW_TYPE_3D
                                             : VK_IMAGE_VIEW_TYPE_2D;
        const VkImage image = *texture.image;
        const auto all_levels = ColorRange(0, texture.levels);
        texture.sampled = create_view(image, type, format, all_levels, VK_IMAGE_USAGE_SAMPLED_BIT);
        if (has_srgb) {
            texture.sampled_srgb =
                create_view(image, type, COLOR_FORMAT_SRGB, all_levels, VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        if (render_target) {
            texture.target = create_view(image, type, format, ColorRange(), target_usage);
            if (has_srgb) {
                texture.target_srgb =
                    create_view(image, type, COLOR_FORMAT_SRGB, ColorRange(), target_usage);
            }
        }
        if (storage) {
            for (u32 level = 0; level < texture.levels; ++level) {
                texture.storage.push_back(create_view(image, type, format, ColorRange(level),
                                                      VK_IMAGE_USAGE_STORAGE_BIT));
            }
        }
        new_textures.push_back(&texture);
    };

    fx::texture_desc screen_desc{};
    screen_desc.width = request.extent.width;
    screen_desc.height = request.extent.height;
    create_texture(r.color, screen_desc, COLOR_FORMAT, true, false);
    create_texture(r.color_copy, screen_desc, COLOR_FORMAT, false, false);
    create_texture(r.depth, screen_desc, DEPTH_FORMAT, true, false);
    create_texture(r.empty, {}, COLOR_FORMAT, false, false);
    for (const auto& [name, texture] : request.textures) {
        create_texture(r.textures[name], texture.desc, ConvertFormat(texture.desc.format),
                       texture.render_target, texture.storage);
    }

    // Look only at techniques that are switched on.
    const auto find_effect = [&](const std::string& file) {
        return std::ranges::find(request.effects, file, &CompiledEffect::file_name) -
               request.effects.begin();
    };
    const auto find_technique = [&](const TechniqueId& id) -> const fx::technique* {
        const auto& techniques = request.effects[find_effect(id.file)]->module.techniques;
        const auto it = std::ranges::find(techniques, id.technique, &fx::technique::name);
        return it != techniques.end() ? &*it : nullptr;
    };

    u32 num_passes = 0;
    u32 num_samplers = 0;
    u32 num_storages = 0;
    bool needs_stencil = false;
    const auto uses_stencil = [&](const fx::pass& pass) {
        return pass.stencil_enable && pass.cs_entry_point.empty() &&
               (pass.viewport_width == 0 || pass.viewport_width == request.extent.width) &&
               (pass.viewport_height == 0 || pass.viewport_height == request.extent.height);
    };
    for (const auto& id : request.techniques) {
        if (const auto* technique = find_technique(id)) {
            for (const auto& pass : technique->passes) {
                ++num_passes;
                num_samplers += static_cast<u32>(pass.texture_bindings.size());
                num_storages += static_cast<u32>(pass.storage_bindings.size());
                needs_stencil |= uses_stencil(pass);
            }
        }
    }

    VkFormat stencil_format = VK_FORMAT_UNDEFINED;
    if (needs_stencil) {
        for (const VkFormat format :
             {VK_FORMAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
            if (device.IsFormatSupported(format, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                         FormatType::Optimal)) {
                stencil_format = format;
                break;
            }
        }
        r.stencil = allocator.CreateImage({
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = stencil_format,
            .extent = {request.extent.width, request.extent.height, 1},
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        });
    }
    const VkImageAspectFlags stencil_aspects =
        VK_IMAGE_ASPECT_STENCIL_BIT |
        (stencil_format == VK_FORMAT_S8_UINT ? 0 : VK_IMAGE_ASPECT_DEPTH_BIT);
    if (needs_stencil) {
        r.stencil_view = logical.CreateImageView({
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .image = *r.stencil,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = stencil_format,
            .components{},
            .subresourceRange{stencil_aspects, 0, 1, 0, 1},
        });
    }

    // Uniforms
    for (const auto& compiled : request.effects) {
        auto& effect = r.effects.emplace_back();
        effect.compiled = compiled;
        const u32 size = (std::max<u32>)((compiled->module.total_uniform_size + 15) & ~15u, 16);
        if (size > MAX_UNIFORM_SIZE) {
            throw vk::Exception(VK_ERROR_TOO_MANY_OBJECTS);
        }
        effect.uniform_data.resize(size);
        effect.uniform_buffer = allocator.CreateBuffer(
            {
                .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .size = size,
                .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                .queueFamilyIndexCount = 0,
                .pQueueFamilyIndices = nullptr,
            },
            MemoryUsage::DeviceLocal);
        for (const auto& uniform : compiled->module.uniforms) {
            StoreUniform(uniform, nullptr, effect.uniform_data);
            if (auto source = AnnotationString(uniform.annotations, "source"); !source.empty()) {
                effect.animated.push_back({&uniform, std::move(source), {}});
            }
        }
    }

    // Descriptors
    const std::array pool_sizes{
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, (std::max)(num_passes, 1u)},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                             (std::max)(num_samplers, 1u)},
        VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, (std::max)(num_storages, 1u)},
    };
    r.descriptor_pool = logical.CreateDescriptorPool({
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = (std::max)(num_passes, 1u) * 3,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    });

    const auto create_sampler = [&](const fx::sampler_desc& info) {
        const u32 filter = static_cast<u32>(info.filter);
        const bool anisotropic = info.filter == fx::filter_mode::anisotropic;
        const auto linear = [&](u32 bit) { return anisotropic || (filter & bit) != 0; };
        r.samplers.push_back(logical.CreateSampler({
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .magFilter = linear(0x4) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .minFilter = linear(0x10) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .mipmapMode =
                linear(0x1) ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = ConvertAddressMode(info.address_u),
            .addressModeV = ConvertAddressMode(info.address_v),
            .addressModeW = ConvertAddressMode(info.address_w),
            .mipLodBias = std::clamp(info.lod_bias, -15.0f, 15.0f),
            .anisotropyEnable = anisotropic ? VK_TRUE : VK_FALSE,
            .maxAnisotropy = anisotropic ? 16.0f : 1.0f,
            .compareEnable = VK_FALSE,
            .compareOp = VK_COMPARE_OP_NEVER,
            .minLod = std::clamp(info.min_lod, 0.0f, 1000.0f),
            .maxLod = std::clamp(info.max_lod, 0.0f, 1000.0f),
            .borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
            .unnormalizedCoordinates = VK_FALSE,
        }));
        return *r.samplers.back();
    };

    const auto create_render_pass = [&](const std::vector<VkFormat>& formats, bool clear,
                                        VkFormat stencil, bool clear_stencil) {
        std::vector<VkAttachmentDescription> attachments;
        std::vector<VkAttachmentReference> references;
        for (const VkFormat format : formats) {
            references.push_back({static_cast<u32>(attachments.size()), VK_IMAGE_LAYOUT_GENERAL});
            attachments.push_back({
                .flags = 0,
                .format = format,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
                .finalLayout = VK_IMAGE_LAYOUT_GENERAL,
            });
        }
        const VkAttachmentReference stencil_reference{static_cast<u32>(attachments.size()),
                                                      VK_IMAGE_LAYOUT_GENERAL};
        if (stencil != VK_FORMAT_UNDEFINED) {
            attachments.push_back({
                .flags = 0,
                .format = stencil,
                .samples = VK_SAMPLE_COUNT_1_BIT,
                .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                .stencilLoadOp =
                    clear_stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
                .stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE,
                .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
                .finalLayout = VK_IMAGE_LAYOUT_GENERAL,
            });
        }
        const VkSubpassDescription subpass{
            .flags = 0,
            .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
            .inputAttachmentCount = 0,
            .pInputAttachments = nullptr,
            .colorAttachmentCount = static_cast<u32>(references.size()),
            .pColorAttachments = references.data(),
            .pResolveAttachments = nullptr,
            .pDepthStencilAttachment =
                stencil != VK_FORMAT_UNDEFINED ? &stencil_reference : nullptr,
            .preserveAttachmentCount = 0,
            .pPreserveAttachments = nullptr,
        };
        return logical.CreateRenderPass({
            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .attachmentCount = static_cast<u32>(attachments.size()),
            .pAttachments = attachments.data(),
            .subpassCount = 1,
            .pSubpasses = &subpass,
            .dependencyCount = 0,
            .pDependencies = nullptr,
        });
    };
    const auto create_framebuffer = [&](VkRenderPass render_pass,
                                        const std::vector<VkImageView>& views, VkExtent2D size) {
        return logical.CreateFramebuffer({
            .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .renderPass = render_pass,
            .attachmentCount = static_cast<u32>(views.size()),
            .pAttachments = views.data(),
            .width = size.width,
            .height = size.height,
            .layers = 1,
        });
    };
    struct ShaderStage {
        VkShaderModule shader;
        const char* entry_point;
    };
    const auto create_pipeline = [&](ShaderStage vertex, ShaderStage fragment,
                                     VkPipelineLayout layout, VkRenderPass render_pass,
                                     u32 num_targets, const fx::pass& state, bool stencil) {
        std::vector<VkPipelineShaderStageCreateInfo> stages;
        const auto add_stage = [&](VkShaderStageFlagBits stage, const ShaderStage& shader) {
            stages.push_back({
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .stage = stage,
                .module = shader.shader,
                .pName = shader.entry_point,
                .pSpecializationInfo = nullptr,
            });
        };
        add_stage(VK_SHADER_STAGE_VERTEX_BIT, vertex);
        if (fragment.shader) {
            add_stage(VK_SHADER_STAGE_FRAGMENT_BIT, fragment);
        }
        const VkPipelineVertexInputStateCreateInfo vertex_input{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        };
        const VkPipelineInputAssemblyStateCreateInfo input_assembly{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .topology = ConvertTopology(state.topology),
            .primitiveRestartEnable = VK_FALSE,
        };
        const VkPipelineViewportStateCreateInfo viewport{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .viewportCount = 1,
            .pViewports = nullptr,
            .scissorCount = 1,
            .pScissors = nullptr,
        };
        const VkPipelineRasterizationStateCreateInfo rasterization{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .depthClampEnable = VK_FALSE,
            .rasterizerDiscardEnable = VK_FALSE,
            .polygonMode = VK_POLYGON_MODE_FILL,
            .cullMode = VK_CULL_MODE_NONE,
            .frontFace = VK_FRONT_FACE_CLOCKWISE,
            .depthBiasEnable = VK_FALSE,
            .depthBiasConstantFactor = 0.0f,
            .depthBiasClamp = 0.0f,
            .depthBiasSlopeFactor = 0.0f,
            .lineWidth = 1.0f,
        };
        const VkPipelineMultisampleStateCreateInfo multisample{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
            .sampleShadingEnable = VK_FALSE,
            .minSampleShading = 0.0f,
            .pSampleMask = nullptr,
            .alphaToCoverageEnable = VK_FALSE,
            .alphaToOneEnable = VK_FALSE,
        };
        const VkStencilOpState stencil_state{
            .failOp = ConvertStencilOp(state.stencil_fail_op),
            .passOp = ConvertStencilOp(state.stencil_pass_op),
            .depthFailOp = ConvertStencilOp(state.stencil_depth_fail_op),
            .compareOp = static_cast<VkCompareOp>(state.stencil_comparison_func),
            .compareMask = state.stencil_read_mask,
            .writeMask = state.stencil_write_mask,
            .reference = state.stencil_reference_value,
        };
        const VkPipelineDepthStencilStateCreateInfo depth_stencil{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .depthTestEnable = VK_FALSE,
            .depthWriteEnable = VK_FALSE,
            .depthCompareOp = VK_COMPARE_OP_ALWAYS,
            .depthBoundsTestEnable = VK_FALSE,
            .stencilTestEnable = stencil ? VK_TRUE : VK_FALSE,
            .front = stencil_state,
            .back = stencil_state,
            .minDepthBounds = 0.0f,
            .maxDepthBounds = 1.0f,
        };
        std::array<VkPipelineColorBlendAttachmentState, 8> blend_attachments{};
        for (u32 i = 0; i < num_targets; ++i) {
            blend_attachments[i] = {
                .blendEnable = state.blend_enable[i] ? VK_TRUE : VK_FALSE,
                .srcColorBlendFactor = ConvertBlendFactor(state.source_color_blend_factor[i]),
                .dstColorBlendFactor = ConvertBlendFactor(state.dest_color_blend_factor[i]),
                .colorBlendOp = ConvertBlendOp(state.color_blend_op[i]),
                .srcAlphaBlendFactor = ConvertBlendFactor(state.source_alpha_blend_factor[i]),
                .dstAlphaBlendFactor = ConvertBlendFactor(state.dest_alpha_blend_factor[i]),
                .alphaBlendOp = ConvertBlendOp(state.alpha_blend_op[i]),
                .colorWriteMask = state.render_target_write_mask[i],
            };
        }
        const VkPipelineColorBlendStateCreateInfo color_blend{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .logicOpEnable = VK_FALSE,
            .logicOp = VK_LOGIC_OP_COPY,
            .attachmentCount = num_targets,
            .pAttachments = blend_attachments.data(),
            .blendConstants{},
        };
        constexpr std::array dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        const VkPipelineDynamicStateCreateInfo dynamic{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .dynamicStateCount = static_cast<u32>(dynamic_states.size()),
            .pDynamicStates = dynamic_states.data(),
        };
        return logical.CreateGraphicsPipeline({
            .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .stageCount = static_cast<u32>(stages.size()),
            .pStages = stages.data(),
            .pVertexInputState = &vertex_input,
            .pInputAssemblyState = &input_assembly,
            .pTessellationState = nullptr,
            .pViewportState = &viewport,
            .pRasterizationState = &rasterization,
            .pMultisampleState = &multisample,
            .pDepthStencilState = &depth_stencil,
            .pColorBlendState = &color_blend,
            .pDynamicState = &dynamic,
            .layout = layout,
            .renderPass = render_pass,
            .subpass = 0,
            .basePipelineHandle = nullptr,
            .basePipelineIndex = 0,
        });
    };

    // The two passes that bring the game's picture and depth in.
    r.input_set_layout =
        CreateWrappedDescriptorSetLayout(device, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER});
    {
        const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 * sizeof(f32)};
        r.input_layout = logical.CreatePipelineLayout({
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .setLayoutCount = 1,
            .pSetLayouts = r.input_set_layout.address(),
            .pushConstantRangeCount = 1,
            .pPushConstantRanges = &range,
        });
    }
    r.input_pool = CreateWrappedDescriptorPool(device, TIMING_SLOTS * 2, TIMING_SLOTS * 2);
    r.input_sets = CreateWrappedDescriptorSets(
        r.input_pool, std::vector<VkDescriptorSetLayout>(TIMING_SLOTS * 2, *r.input_set_layout));
    r.input_sampler = CreateNearestNeighborSampler(device);
    r.input_vertex = CreateWrappedShaderModule(device, EFFECT_INPUT_VERT_SPV);
    r.input_fragment = CreateWrappedShaderModule(device, EFFECT_INPUT_FRAG_SPV);
    const auto create_input = [&](Resources::Input& input, const Texture& texture) {
        input.render_pass = create_render_pass({texture.format}, false, VK_FORMAT_UNDEFINED, false);
        input.framebuffer = create_framebuffer(*input.render_pass, {*texture.target}, r.extent);
        input.pipeline = create_pipeline({*r.input_vertex, "main"}, {*r.input_fragment, "main"},
                                         *r.input_layout, *input.render_pass, 1, fx::pass{}, false);
    };
    create_input(r.color_input, r.color);
    create_input(r.depth_input, r.depth);

    // Takes the interface of the game out of the picture and puts it back later.
    constexpr auto SAMPLER = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    r.hud_set_layout = CreateWrappedDescriptorSetLayout(device, {SAMPLER, SAMPLER, SAMPLER});
    r.hud_layout = CreateWrappedPipelineLayout(device, r.hud_set_layout);
    r.hud_pool = CreateWrappedDescriptorPool(device, TIMING_SLOTS * 6, TIMING_SLOTS * 2);
    r.hud_sets = CreateWrappedDescriptorSets(
        r.hud_pool, std::vector<VkDescriptorSetLayout>(TIMING_SLOTS * 2, *r.hud_set_layout));
    r.hud_vertex = CreateWrappedShaderModule(device, EFFECT_HUD_VERT_SPV);
    r.hud_fragment = CreateWrappedShaderModule(device, EFFECT_HUD_FRAG_SPV);
    {
        fx::pass state;
        state.blend_enable[0] = true;
        state.source_color_blend_factor[0] = fx::blend_factor::source_alpha;
        state.dest_color_blend_factor[0] = fx::blend_factor::one_minus_source_alpha;
        state.render_target_write_mask[0] = 0x7;
        r.hud_pipeline =
            create_pipeline({*r.hud_vertex, "main"}, {*r.hud_fragment, "main"}, *r.hud_layout,
                            *r.color_input.render_pass, 1, state, false);
    }

    // The effects
    std::map<std::pair<size_t, std::string>, VkShaderModule> modules;
    const auto get_module = [&](size_t effect, const std::string& entry_point) {
        const auto [it, inserted] = modules.try_emplace({effect, entry_point});
        if (inserted) {
            r.shader_modules.push_back(
                CreateWrappedShaderModule(device, request.effects[effect]->spirv.at(entry_point)));
            it->second = *r.shader_modules.back();
        }
        return ShaderStage{it->second, entry_point.c_str()};
    };
    /// Looks up a texture for a neural network. They all have to have the same size.
    const auto find_image = [&](const fx::effect_module& module, const char* name,
                                VkExtent2D& extent, NeuralImage& image) {
        const auto info = std::ranges::find(module.textures, name, &fx::texture::name);
        const auto it =
            info != module.textures.end() ? r.textures.find(info->unique_name) : r.textures.end();
        if (it == r.textures.end() || (image.writable && it->second.storage.empty())) {
            return false;
        }
        const Texture& texture = it->second;
        image.image = *texture.image;
        image.view = image.writable ? *texture.storage[0] : *texture.sampled;
        image.format = texture.format;
        const VkExtent2D size{texture.extent.width, texture.extent.height};
        if (extent.width == 0) {
            extent = size;
        }
        return size.width == extent.width && size.height == extent.height;
    };
    const auto setup_neural = [&](const fx::effect_module& module) {
        NeuralFrame frame;
        const auto find = [&](const char* name, NeuralImage& image) {
            return find_image(module, name, frame.extent, image);
        };
        frame.output.writable = true;
        if (!find("RL_NeuralColor", frame.color) || !find("RL_NeuralDepth", frame.depth) ||
            !find("RL_NeuralMotion", frame.motion) || !find("RL_NeuralOutput", frame.output)) {
            return false;
        }
        if (!neural || !neural->Error().empty()) {
            // The user may have replaced the file. The old one has to go first.
            neural.reset();
            neural = CreateNeuralBackend(device, library.DlssDirectory());
        }
        r.neural = frame;
        return true;
    };
    const auto setup_reconstruction = [&](const fx::effect_module& module) {
        ReconstructionFrame frame;
        const auto find = [&](const char* name, NeuralImage& image) {
            return find_image(module, name, frame.extent, image);
        };
        frame.output.writable = true;
        if (!find("RL_RayLight", frame.light) || !find("RL_RayDepth", frame.depth) ||
            !find("RL_RayMotion", frame.motion) || !find("RL_RayNormal", frame.normal) ||
            !find("RL_RayDiffuse", frame.diffuse) || !find("RL_RaySpecular", frame.specular) ||
            !find("RL_RayReconstructed", frame.output)) {
            return false;
        }
        if (reconstruction && !reconstruction->Error().empty()) {
            // The user may have added the missing file.
            reconstruction.reset();
        }
        r.reconstruction = frame;
        return true;
    };
    const auto setup_rays = [&](const fx::effect_module& module) {
        if (!device.IsRayTracingSupported()) {
            library.ReportMessages(library.Messages() +
                                   "error: this graphics card or its driver cannot trace rays\n");
            return false;
        }
        const auto find = [&](const char* name) -> const Texture* {
            const auto info = std::ranges::find(module.textures, name, &fx::texture::name);
            const auto it = info != module.textures.end() ? r.textures.find(info->unique_name)
                                                          : r.textures.end();
            return it != r.textures.end() ? &it->second : nullptr;
        };
        const Texture* const color = find("RL_RayColor");
        const Texture* const depth = find("RL_RayDepth");
        const std::array outputs{find("RL_RayLight"), find("RL_RayNormal"), find("RL_RayMirror")};
        if (!color || !depth || std::ranges::any_of(outputs, [](const Texture* texture) {
                return !texture || texture->storage.empty() ||
                       texture->format != VK_FORMAT_R16G16B16A16_SFLOAT;
            })) {
            return false;
        }
        const VkExtent2D size{outputs[0]->extent.width, outputs[0]->extent.height};
        for (const Texture* texture : {depth, outputs[1], outputs[2]}) {
            if (texture->extent.width != size.width || texture->extent.height != size.height) {
                return false;
            }
        }
        r.tracer.emplace(device, RayTracer::Images{
                                     .color = *color->sampled,
                                     .depth = *depth->sampled,
                                     .light = *outputs[0]->storage[0],
                                     .normal = *outputs[1]->storage[0],
                                     .mirror = *outputs[2]->storage[0],
                                     .extent = size,
                                     .picture = r.extent,
                                 });
        return true;
    };
    for (const auto& id : request.techniques) {
        const auto* const technique_info = find_technique(id);
        if (!technique_info) {
            continue;
        }
        const size_t effect_index = find_effect(id.file);
        const auto& module = request.effects[effect_index]->module;
        auto& technique = r.techniques.emplace_back();
        technique.id = id;

        for (const auto& info : technique_info->passes) {
            auto& pass = technique.passes.emplace_back();
            pass.compute = !info.cs_entry_point.empty();
            if (pass.compute && info.name == NEURAL_PASS && !r.neural) {
                pass.neural = setup_neural(module);
                r.neural_effect = effect_index;
            }
            if (pass.compute && info.name == RAY_PASS && !r.tracer) {
                pass.rays = setup_rays(module);
                r.ray_effect = effect_index;
            }
            if (pass.compute && info.name == RECONSTRUCTION_PASS && r.tracer && !r.reconstruction &&
                r.ray_effect == effect_index) {
                pass.reconstruction = setup_reconstruction(module);
            }

            // Set 0 has the uniforms, set 1 the textures and set 2 the writable textures.
            std::vector<VkDescriptorSetLayoutBinding> texture_bindings;
            std::vector<VkDescriptorSetLayoutBinding> storage_bindings;
            std::vector<VkDescriptorImageInfo> image_infos;
            image_infos.reserve(info.texture_bindings.size() + info.storage_bindings.size());
            std::vector<VkWriteDescriptorSet> writes;
            const auto add_binding = [&](std::vector<VkDescriptorSetLayoutBinding>& list,
                                         u32 binding, VkDescriptorType type,
                                         VkDescriptorImageInfo image) {
                list.push_back({binding, type, 1, VK_SHADER_STAGE_ALL, nullptr});
                writes.push_back({
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .pNext = nullptr,
                    .dstSet = {},
                    .dstBinding = binding,
                    .dstArrayElement = 0,
                    .descriptorCount = 1,
                    .descriptorType = type,
                    .pImageInfo = &image_infos.emplace_back(image),
                    .pBufferInfo = nullptr,
                    .pTexelBufferView = nullptr,
                });
            };
            std::set<Texture*> modified;
            for (const auto& binding : info.texture_bindings) {
                const auto& sampler = module.samplers.at(binding.index);
                const auto texture_info = std::ranges::find(module.textures, sampler.texture_name,
                                                            &fx::texture::unique_name);
                const Texture* texture = &r.empty;
                if (texture_info != module.textures.end()) {
                    if (texture_info->semantic.empty()) {
                        texture = &r.textures.at(sampler.texture_name);
                    } else if (texture_info->semantic == "COLOR") {
                        texture = &r.color_copy;
                    } else if (texture_info->semantic == "DEPTH") {
                        texture = &r.depth;
                        r.uses_depth = true;
                    }
                }
                add_binding(texture_bindings, binding.entry_point_binding,
                            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                            {create_sampler(sampler),
                             binding.srgb && texture->sampled_srgb ? *texture->sampled_srgb
                                                                   : *texture->sampled,
                             VK_IMAGE_LAYOUT_GENERAL});
            }
            const size_t num_texture_writes = writes.size();
            for (const auto& binding : info.storage_bindings) {
                const auto& storage = module.storages.at(binding.index);
                auto& texture = r.textures.at(storage.texture_name);
                add_binding(storage_bindings, binding.entry_point_binding,
                            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                            {VK_NULL_HANDLE,
                             *texture.storage.at(
                                 (std::min<size_t>)(storage.level, texture.storage.size() - 1)),
                             VK_IMAGE_LAYOUT_GENERAL});
                modified.insert(&texture);
            }

            const VkDescriptorSetLayoutBinding uniform_binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                                               1, VK_SHADER_STAGE_ALL, nullptr};
            std::array<VkDescriptorSetLayout, 3> layouts{};
            const auto create_set_layout = [&](size_t index,
                                               std::span<const VkDescriptorSetLayoutBinding> list) {
                r.set_layouts.push_back(logical.CreateDescriptorSetLayout({
                    .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .bindingCount = static_cast<u32>(list.size()),
                    .pBindings = list.data(),
                }));
                layouts[index] = *r.set_layouts.back();
            };
            create_set_layout(0, std::span{&uniform_binding, 1});
            create_set_layout(1, texture_bindings);
            create_set_layout(2, storage_bindings);
            const auto& sets = r.descriptor_sets.emplace_back(CreateWrappedDescriptorSets(
                r.descriptor_pool,
                vk::Span<VkDescriptorSetLayout>(layouts.data(), layouts.size())));
            pass.uniform_set = sets[0];
            pass.sampler_set = sets[1];
            pass.storage_set = sets[2];
            for (size_t i = 0; i < writes.size(); ++i) {
                writes[i].dstSet = i < num_texture_writes ? pass.sampler_set : pass.storage_set;
            }
            const VkDescriptorBufferInfo uniform_info{*r.effects[effect_index].uniform_buffer, 0,
                                                      VK_WHOLE_SIZE};
            writes.push_back({
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .pNext = nullptr,
                .dstSet = pass.uniform_set,
                .dstBinding = 0,
                .dstArrayElement = 0,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                .pImageInfo = nullptr,
                .pBufferInfo = &uniform_info,
                .pTexelBufferView = nullptr,
            });
            logical.UpdateDescriptorSets(writes, {});
            pass.layout = logical.CreatePipelineLayout({
                .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                .pNext = nullptr,
                .flags = 0,
                .setLayoutCount = static_cast<u32>(layouts.size()),
                .pSetLayouts = layouts.data(),
                .pushConstantRangeCount = 0,
                .pPushConstantRanges = nullptr,
            });

            if (pass.compute) {
                pass.dispatch = {info.viewport_width, info.viewport_height,
                                 info.viewport_dispatch_z};
                const auto shader = get_module(effect_index, info.cs_entry_point);
                pass.pipeline = logical.CreateComputePipeline({
                    .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                    .pNext = nullptr,
                    .flags = 0,
                    .stage{
                        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                        .pNext = nullptr,
                        .flags = 0,
                        .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                        .module = shader.shader,
                        .pName = shader.entry_point,
                        .pSpecializationInfo = nullptr,
                    },
                    .layout = *pass.layout,
                    .basePipelineHandle = nullptr,
                    .basePipelineIndex = 0,
                });
            } else {
                std::vector<VkFormat> formats;
                std::vector<VkImageView> views;
                pass.extent = {info.viewport_width, info.viewport_height};
                pass.num_vertices = info.num_vertices;
                if (info.render_target_names[0].empty()) {
                    pass.writes_back_buffer = true;
                    pass.extent = r.extent;
                    formats.push_back(info.srgb_write_enable ? COLOR_FORMAT_SRGB : COLOR_FORMAT);
                    views.push_back(info.srgb_write_enable ? *r.color.target_srgb
                                                           : *r.color.target);
                } else {
                    for (const auto& name : info.render_target_names) {
                        if (name.empty()) {
                            break;
                        }
                        auto& texture = r.textures.at(name);
                        const bool srgb = info.srgb_write_enable && texture.target_srgb;
                        formats.push_back(srgb ? COLOR_FORMAT_SRGB : texture.format);
                        views.push_back(srgb ? *texture.target_srgb : *texture.target);
                        // A shared texture may be smaller than this effect asked for.
                        pass.extent.width = (std::min)(pass.extent.width, texture.extent.width);
                        pass.extent.height = (std::min)(pass.extent.height, texture.extent.height);
                        modified.insert(&texture);
                    }
                }
                const bool stencil = uses_stencil(info);
                const bool clear_stencil = stencil && !technique.uses_stencil;
                technique.uses_stencil |= stencil;
                const u32 num_targets = static_cast<u32>(formats.size());
                pass.num_clears = num_targets + (stencil ? 1 : 0);
                pass.render_pass = create_render_pass(
                    formats, info.clear_render_targets,
                    stencil ? stencil_format : VK_FORMAT_UNDEFINED, clear_stencil);
                if (stencil) {
                    views.push_back(*r.stencil_view);
                }
                pass.framebuffer = create_framebuffer(*pass.render_pass, views, pass.extent);
                pass.pipeline = create_pipeline(
                    get_module(effect_index, info.vs_entry_point),
                    info.ps_entry_point.empty() ? ShaderStage{}
                                                : get_module(effect_index, info.ps_entry_point),
                    *pass.layout, *pass.render_pass, num_targets, info, stencil);
            }
            if (info.generate_mipmaps) {
                for (Texture* const texture : modified) {
                    if (texture->levels > 1 && !IsIntegerFormat(texture->format)) {
                        pass.mipmaps.push_back(texture);
                    }
                }
            }
        }
    }

    const u32 num_queries = static_cast<u32>(r.techniques.size() + 1);
    r.query_pool = logical.CreateQueryPool({
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .queryType = VK_QUERY_TYPE_TIMESTAMP,
        .queryCount = num_queries * TIMING_SLOTS,
        .pipelineStatistics = 0,
    });
    r.timing_sums.resize(r.techniques.size());

    // Clear everything once and upload the picture files.
    struct Upload {
        vk::Buffer buffer;
        const Texture* texture;
    };
    std::vector<Upload> uploads;
    for (const auto& [name, texture] : request.textures) {
        if (texture.pixels.empty()) {
            continue;
        }
        auto& upload = uploads.emplace_back();
        upload.texture = &r.textures.at(name);
        upload.buffer = CreateWrappedBuffer(allocator, texture.pixels.size(), MemoryUsage::Upload);
        std::ranges::copy(texture.pixels, upload.buffer.Mapped().begin());
        upload.buffer.Flush();
    }
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([&](vk::CommandBuffer cmdbuf) {
        const auto prepare = [&](VkImage image, VkImageSubresourceRange range) {
            const VkImageMemoryBarrier barrier{
                .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                .pNext = nullptr,
                .srcAccessMask = 0,
                .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                .image = image,
                .subresourceRange = range,
            };
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, EFFECT_STAGES, 0, barrier);
        };
        for (const Texture* texture : new_textures) {
            const auto range = ColorRange(0, texture->levels);
            prepare(*texture->image, range);
            cmdbuf.ClearColorImage(*texture->image, VK_IMAGE_LAYOUT_GENERAL, {}, range);
        }
        if (needs_stencil) {
            prepare(*r.stencil, {stencil_aspects, 0, 1, 0, 1});
        }
        MemoryBarrier(cmdbuf);
        for (const auto& upload : uploads) {
            const VkBufferImageCopy copy{
                .bufferOffset = 0,
                .bufferRowLength = 0,
                .bufferImageHeight = 0,
                .imageSubresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                .imageOffset{},
                .imageExtent = upload.texture->extent,
            };
            cmdbuf.CopyBufferToImage(*upload.buffer, *upload.texture->image,
                                     VK_IMAGE_LAYOUT_GENERAL, copy);
        }
        MemoryBarrier(cmdbuf);
        for (const auto& upload : uploads) {
            GenerateMipmaps(cmdbuf, *upload.texture->image, upload.texture->extent,
                            upload.texture->levels);
        }
    });
    scheduler.Finish();
    return result;
}

void EffectChain::LoadValues() {
    auto& r = *resources;
    if (const u64 revision = library.ValueRevision(); r.value_revision != revision) {
        r.value_revision = revision;
        const Preset preset = library.GetPreset();
        for (auto& effect : r.effects) {
            const auto file = preset.values.find(effect.compiled->file_name);
            for (const auto& uniform : effect.compiled->module.uniforms) {
                const std::vector<double>* value = nullptr;
                if (file != preset.values.end()) {
                    const auto it = file->second.find(uniform.name);
                    value = it != file->second.end() ? &it->second : nullptr;
                }
                StoreUniform(uniform, value, effect.uniform_data);
            }
        }
    }
}

void EffectChain::UpdateUniforms() {
    auto& r = *resources;
    const auto now = std::chrono::steady_clock::now();
    const double frame_ms = std::chrono::duration<double, std::milli>(now - last_time).count();
    const double timer_ms = std::chrono::duration<double, std::milli>(now - start_time).count();
    last_time = now;
    r.frame_milliseconds = static_cast<float>(frame_ms);

    for (auto& effect : r.effects) {
        for (auto& [uniform, source, state] : effect.animated) {
            const auto& annotations = uniform->annotations;
            std::vector<double> value;
            if (source == "frametime") {
                value = {frame_ms};
            } else if (source == "framecount") {
                // A boolean switches every frame.
                value = {static_cast<double>(uniform->type.is_boolean() ? frame_count % 2
                                                                        : frame_count % 0x1000000)};
            } else if (source == "timer") {
                value = {timer_ms};
            } else if (source == "random") {
                const double low = AnnotationNumber(annotations, "min", 0.0);
                const double high = AnnotationNumber(annotations, "max", 32767.0);
                value = {std::floor(low + (random() % 0x10000) / 65536.0 * (high - low + 1.0))};
            } else if (source == "pingpong") {
                const double low = AnnotationNumber(annotations, "min", 0.0);
                const double high = AnnotationNumber(annotations, "max", 1.0);
                const double step = AnnotationNumber(annotations, "step", 1.0) * frame_ms / 1000.0;
                state[1] = state[1] < 0.0 ? -1.0 : 1.0;
                state[0] = std::clamp(state[0] + state[1] * step, low, (std::max)(low, high));
                if (state[0] >= high) {
                    state[1] = -1.0;
                } else if (state[0] <= low) {
                    state[1] = 1.0;
                }
                value = {state[0], state[1]};
            } else if (source == "date") {
                const std::time_t time = std::time(nullptr);
                std::tm local{};
#ifdef _WIN32
                localtime_s(&local, &time);
#else
                localtime_r(&time, &local);
#endif
                value = {local.tm_year + 1900.0, local.tm_mon + 1.0,
                         static_cast<double>(local.tm_mday),
                         local.tm_hour * 3600.0 + local.tm_min * 60.0 + local.tm_sec};
            } else if (source == "rl_reprojection") {
                value.assign(r.reprojection.begin(), r.reprojection.end());
            } else if (source == "rl_neural_reprojection") {
                value.assign(r.neural_reprojection.begin(), r.neural_reprojection.end());
            } else if (source == "rl_neural_skipped") {
                value = {r.neural_skipped ? 1.0 : 0.0};
            } else if (source == "rl_has_camera") {
                value = {r.has_reprojection ? 1.0 : 0.0};
            } else if (source == "bufready_depth") {
                value = {r.has_depth ? 1.0 : 0.0};
            } else {
                continue; // Keyboard, mouse and overlay state stay at their defaults.
            }
            value.resize(uniform->type.components());
            StoreUniform(*uniform, &value, effect.uniform_data);
        }
    }
}

void EffectChain::UpdateNeural(const SceneDepth* depth) {
    auto& r = *resources;
    if (!r.neural) {
        return;
    }
    const auto& effect = r.effects[r.neural_effect];
    const auto read = [&effect](const char* name, auto fallback) {
        return ReadUniform(effect, name, fallback);
    };
    auto& frame = *r.neural;
    const u32 model = read("Model", 1u) == 0 ? 1 : 2;
    if (model != frame.model) {
        if (frame.model != 0) {
            // Nothing may use the old model when it goes away.
            scheduler.Finish();
            neural->Release();
        }
        frame.model = model;
        r.neural_reset = true;
    }
    // Moves points to the last picture that the network saw, which can be two pictures ago.
    r.neural_reprojection = r.reprojection;
    const bool found = r.has_reprojection && !depth->repeated && r.neural_camera;
    if (found) {
        if (const auto matrix = ReprojectionTo(*depth, *r.neural_camera)) {
            r.neural_reprojection = *matrix;
        }
    }
    r.neural_skipped = found && !r.neural_skipped && !r.neural_reset && neural->Error().empty() &&
                       read("Every", 0u) == 1;
    if (r.neural_skipped) {
        return;
    }
    r.neural_camera = r.has_reprojection ? depth->camera : std::nullopt;
    frame.structure = read("Detail", 0.8f);
    frame.tone = read("Light", 0.5f);
    frame.skin = read("Skin", 0.5f);
    // Without the camera, earlier pictures would leave trails.
    const bool history = read("History", 1u) != 0 && r.has_reprojection;
    frame.reset = std::exchange(r.neural_reset, !history) || !history;
    if (!r.neural_error_reported) {
        if (const auto error = neural->Error(); !error.empty()) {
            r.neural_error_reported = true;
            scheduler.Finish();
            neural->Release();
            library.ReportMessages(library.Messages() + "error: DLSS 5: " + error + '\n');
        }
    }
}

void EffectChain::UpdateRays(const SceneDepth* depth) {
    auto& r = *resources;
    r.ray_constants.reset();
    if (!r.tracer || !depth) {
        return;
    }
    const auto& effect = r.effects[r.ray_effect];
    r.ray_constants = MakeRayConstants(*depth, {
                                                   .rays = ReadUniform(effect, "Rays", 1u),
                                                   .size = ReadUniform(effect, "Size", 1.0f),
                                                   .mirror = ReadUniform(effect, "Mirror", 0.0f),
                                                   .frame = static_cast<u32>(frame_count),
                                               });
}

void EffectChain::UpdateReconstruction() {
    auto& r = *resources;
    if (!r.reconstruction) {
        return;
    }
    const bool wanted = ReadUniform(r.effects[r.ray_effect], "Cleaner", 0u) == 1;
    if (!wanted) {
        if (std::exchange(r.reconstruction_active, false)) {
            // Gives back its memory. Nothing may use it when it goes away.
            scheduler.Finish();
            reconstruction->Release();
        }
        return;
    }
    if (!reconstruction) {
        reconstruction = CreateReconstructionBackend(device, library.DlssDirectory());
    }
    // It needs an unbroken line of pictures.
    const bool traced = r.ray_constants.has_value();
    r.reconstruction_reset |= !r.reconstruction_active || !traced;
    r.reconstruction_active = true;
    auto& frame = *r.reconstruction;
    frame.milliseconds = r.frame_milliseconds;
    if (traced) {
        frame.reset = std::exchange(r.reconstruction_reset, false) || !r.has_reprojection;
    }
    if (!r.reconstruction_error_reported) {
        if (const auto error = reconstruction->Error(); !error.empty()) {
            r.reconstruction_error_reported = true;
            library.ReportMessages(library.Messages() + "error: Ray Reconstruction: " + error +
                                   '\n');
        }
    }
}

void EffectChain::ReadTimings(size_t slot) {
    auto& r = *resources;
    if (!std::exchange(r.queries_written[slot], false)) {
        return;
    }
    const u32 num_queries = static_cast<u32>(r.techniques.size() + 1);
    std::vector<u64> stamps(num_queries);
    if (device.GetLogical().GetQueryResults(*r.query_pool, static_cast<u32>(slot) * num_queries,
                                            num_queries, stamps.size() * sizeof(u64), stamps.data(),
                                            sizeof(u64), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) {
        return;
    }
    const double period = device.GetPhysical().GetProperties().limits.timestampPeriod;
    for (size_t i = 0; i < r.techniques.size(); ++i) {
        r.timing_sums[i] += static_cast<double>(stamps[i + 1] - stamps[i]) * period * 1e-6;
    }
    const double triangles = std::exchange(r.triangle_milliseconds[slot], 0.0);
    if (triangles > 0.0) {
        // Collecting the triangles happens while the game draws, but it is part of the price.
        for (size_t i = 0; i < r.techniques.size(); ++i) {
            if (r.techniques[i].id.file == r.effects[r.ray_effect].compiled->file_name) {
                r.timing_sums[i] += triangles;
                break;
            }
        }
    }
    if (++r.timing_samples == TIMING_INTERVAL) {
        std::vector<GpuTiming> timings;
        for (size_t i = 0; i < r.techniques.size(); ++i) {
            timings.push_back({r.techniques[i].id, r.timing_sums[i] / TIMING_INTERVAL});
        }
        library.ReportTimings(std::move(timings));
        std::ranges::fill(r.timing_sums, 0.0);
        r.timing_samples = 0;
    }
}

bool EffectChain::UsesDepth() const {
    return library.IsActive() && resources && resources->uses_depth;
}

bool EffectChain::UsesTriangles() const {
    return library.IsActive() && resources && resources->tracer;
}

bool EffectChain::UsesHud() const {
    return library.IsActive() && resources && library.KeepsHud();
}

bool EffectChain::SharesTriangles() const {
    return UsesTriangles() && ReadUniform(resources->effects[resources->ray_effect], "Scene", 0u);
}

void EffectChain::Draw(VkImage* inout_image, VkImageView* inout_image_view, VkExtent2D extent,
                       const SceneDepth* depth, const HudPicture* hud, bool wait,
                       const PictureId& picture) {
    if (!library.IsActive()) {
        // Comparing with and without effects stays instant, but a longer break frees the memory.
        if (resources && ++inactive_frames >= FRAMES_UNTIL_RELEASE) {
            ReleaseResources();
            if (!pending.valid()) {
                requested_extent = {}; // Compiles them again once they are switched on
            }
        }
        return;
    }
    inactive_frames = 0;
    if (extent.width == 0 || extent.height == 0) {
        return;
    }
    Update(extent, wait);
    if (!resources || resources->extent.width != extent.width ||
        resources->extent.height != extent.height) {
        return;
    }
    auto& r = *resources;
    if (picture.id != 0 && picture == r.last_picture &&
        r.last_revision == library.ValueRevision()) {
        *inout_image = *r.color.image;
        *inout_image_view = *r.color.sampled;
        return;
    }
    r.last_picture = picture;
    r.last_revision = library.ValueRevision();
    const size_t slot = frame_count % TIMING_SLOTS;
    // The slot was last used several frames ago, so this normally does not wait.
    scheduler.Wait(r.input_ticks[slot]);
    ReadTimings(slot);
    r.has_depth = depth != nullptr && depth->view != VK_NULL_HANDLE;
    r.reprojection = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    r.has_reprojection = false;
    if (r.has_depth && depth->camera && (depth->repeated || depth->previous_camera)) {
        // A picture that is shown twice did not move.
        const auto& previous = depth->repeated ? *depth->camera : *depth->previous_camera;
        if (const auto matrix = ReprojectionTo(*depth, previous)) {
            r.reprojection = *matrix;
            r.has_reprojection = true;
        }
    }
    LoadValues();
    UpdateNeural(depth);
    UpdateUniforms();
    UpdateRays(r.has_depth ? depth : nullptr);
    UpdateReconstruction();
    if (r.ray_constants && !depth->repeated) {
        r.triangle_milliseconds[slot] = depth->triangles->milliseconds;
    }

    const VkDescriptorSet color_set = r.input_sets[slot * 2];
    const VkDescriptorSet depth_set = r.input_sets[slot * 2 + 1];
    const bool has_hud = hud != nullptr;
    const VkDescriptorSet remove_set = r.hud_sets[slot * 2];
    const VkDescriptorSet restore_set = r.hud_sets[slot * 2 + 1];
    {
        std::vector<VkDescriptorImageInfo> infos;
        infos.reserve(8);
        std::vector<VkWriteDescriptorSet> writes;
        writes.push_back(
            CreateWriteDescriptorSet(infos, *r.input_sampler, *inout_image_view, color_set, 0));
        if (r.has_depth) {
            writes.push_back(
                CreateWriteDescriptorSet(infos, *r.input_sampler, depth->view, depth_set, 0));
        }
        if (has_hud) {
            const auto add = [&](VkDescriptorSet set, VkImageView picture) {
                const std::array views{picture, hud->shown, hud->without};
                for (u32 i = 0; i < views.size(); ++i) {
                    writes.push_back(
                        CreateWriteDescriptorSet(infos, *r.input_sampler, views[i], set, i));
                }
            };
            add(remove_set, hud->without);
            add(restore_set, *inout_image_view);
        }
        device.GetLogical().UpdateDescriptorSets(writes, {});
    }

    std::array<f32, 4> depth_constants{};
    if (r.has_depth) {
        // Effects always get reversed depth, whatever the game uses.
        depth_constants = {static_cast<f32>(depth->used_extent.width) /
                               static_cast<f32>(depth->extent.width) / depth->shown[0],
                           static_cast<f32>(depth->used_extent.height) /
                               static_cast<f32>(depth->extent.height) / depth->shown[1],
                           depth->reversed ? 1.0f : -1.0f, depth->reversed ? 0.0f : 1.0f};
    }

    // The worker thread records later, so hand it a copy of the values of this frame.
    auto uniforms = std::make_shared<std::vector<std::vector<u8>>>();
    for (const auto& effect : r.effects) {
        uniforms->push_back(effect.uniform_data);
    }
    const u32 num_queries = static_cast<u32>(r.techniques.size() + 1);
    const u32 first_query = static_cast<u32>(slot) * num_queries;
    const bool clear_depth = !r.has_depth && std::exchange(r.depth_drawn, false);
    r.depth_drawn |= r.has_depth;

    scheduler.RequestOutsideRenderPassOperationContext();
    // DLSS 5 and Ray Reconstruction keep state between frames, so this must run in order.
    scheduler.RecordOrdered([resources = &r, uniforms, depth_constants, color_set, depth_set, first_query,
                      num_queries, has_depth = r.has_depth, clear_depth, has_hud, remove_set,
                      restore_set, backend = neural.get(), neural_frame = r.neural,
                      neural_skipped = r.neural_skipped,
                      ray_constants = r.ray_constants,
                      denoiser = r.reconstruction_active && r.ray_constants ? reconstruction.get()
                                                                            : nullptr,
                      light_frame = r.reconstruction](vk::CommandBuffer cmdbuf) {
        const auto& chain = *resources;
        cmdbuf.ResetQueryPool(*chain.query_pool, first_query, num_queries);
        // Wait for the game's own drawing, whatever kind of command it was.
        MemoryBarrier(cmdbuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, EFFECT_STAGES);
        cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, *chain.query_pool, first_query);
        for (size_t i = 0; i < uniforms->size(); ++i) {
            const auto& data = (*uniforms)[i];
            cmdbuf.UpdateBuffer(*chain.effects[i].uniform_buffer, 0, data.size(), data.data());
        }

        const auto set_viewport = [&](VkExtent2D size) {
            const VkViewport viewport{
                0.0f, 0.0f, static_cast<f32>(size.width), static_cast<f32>(size.height),
                0.0f, 1.0f};
            const VkRect2D scissor{{}, size};
            cmdbuf.SetViewport(0, viewport);
            cmdbuf.SetScissor(0, scissor);
        };
        const auto draw_input = [&](const Resources::Input& input, VkDescriptorSet set,
                                    const std::array<f32, 4>& constants) {
            BeginRenderPass(cmdbuf, *input.render_pass, *input.framebuffer, chain.extent);
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, *input.pipeline);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, *chain.input_layout, 0, set,
                                      {});
            cmdbuf.PushConstants(*chain.input_layout, VK_SHADER_STAGE_FRAGMENT_BIT, constants);
            set_viewport(chain.extent);
            cmdbuf.Draw(3, 1, 0, 0);
            cmdbuf.EndRenderPass();
        };
        const auto draw_hud = [&](VkDescriptorSet set) {
            BeginRenderPass(cmdbuf, *chain.color_input.render_pass, *chain.color_input.framebuffer,
                            chain.extent);
            cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, *chain.hud_pipeline);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, *chain.hud_layout, 0, set,
                                      {});
            set_viewport(chain.extent);
            cmdbuf.Draw(3, 1, 0, 0);
            cmdbuf.EndRenderPass();
        };
        draw_input(chain.color_input, color_set, {1.0f, 1.0f, 1.0f, 0.0f});
        if (has_hud) {
            MemoryBarrier(cmdbuf);
            draw_hud(remove_set);
        }
        if (has_depth) {
            draw_input(chain.depth_input, depth_set, depth_constants);
        } else if (clear_depth) {
            cmdbuf.ClearColorImage(*chain.depth.image, VK_IMAGE_LAYOUT_GENERAL, {}, ColorRange());
        }
        MemoryBarrier(cmdbuf);

        for (size_t index = 0; index < chain.techniques.size(); ++index) {
            const auto& technique = chain.techniques[index];
            bool copy_back_buffer = true;
            for (const auto& pass : technique.passes) {
                if (copy_back_buffer) {
                    const VkImageCopy copy{
                        .srcSubresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .srcOffset{},
                        .dstSubresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                        .dstOffset{},
                        .extent = chain.color.extent,
                    };
                    cmdbuf.CopyImage(*chain.color.image, VK_IMAGE_LAYOUT_GENERAL,
                                     *chain.color_copy.image, VK_IMAGE_LAYOUT_GENERAL, copy);
                    MemoryBarrier(cmdbuf);
                }
                copy_back_buffer = pass.writes_back_buffer;
                if (pass.neural && neural_skipped) {
                    continue;
                }
                if (pass.neural && backend->Record(*cmdbuf, *neural_frame)) {
                    MemoryBarrier(cmdbuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, EFFECT_STAGES);
                    continue;
                }
                if (pass.reconstruction && denoiser && denoiser->Record(*cmdbuf, *light_frame)) {
                    MemoryBarrier(cmdbuf, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, EFFECT_STAGES);
                    continue;
                }
                if (pass.rays && ray_constants) {
                    chain.tracer->Record(cmdbuf, *ray_constants);
                    MemoryBarrier(cmdbuf);
                    continue;
                }

                const auto bind_point =
                    pass.compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS;
                const std::array sets{pass.uniform_set, pass.sampler_set, pass.storage_set};
                cmdbuf.BindPipeline(bind_point, *pass.pipeline);
                cmdbuf.BindDescriptorSets(bind_point, *pass.layout, 0, sets, {});
                if (pass.compute) {
                    cmdbuf.Dispatch(pass.dispatch[0], pass.dispatch[1], pass.dispatch[2]);
                } else {
                    const std::array<VkClearValue, 9> clear_values{};
                    cmdbuf.BeginRenderPass(
                        {
                            .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                            .pNext = nullptr,
                            .renderPass = *pass.render_pass,
                            .framebuffer = *pass.framebuffer,
                            .renderArea{{}, pass.extent},
                            .clearValueCount = pass.num_clears,
                            .pClearValues = clear_values.data(),
                        },
                        VK_SUBPASS_CONTENTS_INLINE);
                    set_viewport(pass.extent);
                    cmdbuf.Draw(pass.num_vertices, 1, 0, 0);
                    cmdbuf.EndRenderPass();
                }
                MemoryBarrier(cmdbuf);
                for (const Texture* texture : pass.mipmaps) {
                    GenerateMipmaps(cmdbuf, *texture->image, texture->extent, texture->levels);
                }
            }
            cmdbuf.WriteTimestamp(VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, *chain.query_pool,
                                  first_query + static_cast<u32>(index) + 1);
        }
        if (has_hud) {
            draw_hud(restore_set);
        }
        MemoryBarrier(cmdbuf, EFFECT_STAGES, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    });
    scheduler.InvalidateState();

    r.input_ticks[slot] = scheduler.CurrentTick();
    r.queries_written[slot] = true;
    ++frame_count;
    *inout_image = *r.color.image;
    *inout_image_view = *r.color.sampled;
}

} // namespace Vulkan

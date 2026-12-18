// Linux replacement for Space Engineers 2's NvNgxWrapper.dll.
//
// The game drives DLSS Super Resolution through D3D12 entry points. On Linux its D3D12 device
// is vkd3d-proton, so this library runs NVIDIA's native Vulkan NGX on the Vulkan objects
// behind that device, recording into the game's own D3D12 command lists through
// vkd3d-proton's ID3D12DXVKInteropDevice1 interface.
//
// This software contains source code provided by NVIDIA Corporation.
//
// Additional permission under GNU AGPL version 3 section 7: if you modify this library, or
// any covered work, by linking or combining it with the NVIDIA NGX SDK (the NGX headers and
// libnvsdk_ngx.a from https://github.com/NVIDIA/DLSS) or a modified version of it, containing
// parts covered by the terms of the NVIDIA RTX SDKs License, the licensors of this library
// grant you additional permission to convey the resulting work. Corresponding Source for a
// non-source form of such a combination shall not include the source code for the parts of
// the NVIDIA NGX SDK used as well as that of the covered work.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include "nvsdk_ngx_helpers.h"
#include "nvsdk_ngx_helpers_vk.h"
#include "nvsdk_ngx_vk.h"

#include <dlfcn.h>
#include <sys/stat.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

using HRESULT = std::int32_t;

struct Guid
{
    std::uint32_t a;
    std::uint16_t b, c;
    std::uint8_t d[8];
};

// ID3D12DXVKInteropDevice1 from vkd3d-proton's vkd3d_device_vkd3d_ext.idl.
const Guid iid_interop_device1 = {0x902d8115, 0x59eb, 0x4406, {0x95, 0x18, 0xfe, 0x00, 0xf9, 0x91, 0xee, 0x65}};

struct InteropDeviceVtbl
{
    HRESULT (*QueryInterface)(void *, const Guid *, void **);
    std::uint32_t (*AddRef)(void *);
    std::uint32_t (*Release)(void *);
    HRESULT (*GetDXGIAdapter)(void *, const Guid *, void **);
    HRESULT (*GetInstanceExtensions)(void *, std::uint32_t *, const char **);
    HRESULT (*GetDeviceExtensions)(void *, std::uint32_t *, const char **);
    HRESULT (*GetDeviceFeatures)(void *, const VkPhysicalDeviceFeatures2 **);
    HRESULT (*GetVulkanHandles)(void *, VkInstance *, VkPhysicalDevice *, VkDevice *);
    HRESULT (*GetVulkanQueueInfo)(void *, void *, VkQueue *, std::uint32_t *);
    void (*GetVulkanImageLayout)(void *, void *resource, std::uint32_t state, VkImageLayout *);
    HRESULT (*GetVulkanResourceInfo)(void *, void *resource, std::uint64_t *, std::uint64_t *);
    HRESULT (*LockCommandQueue)(void *, void *);
    HRESULT (*UnlockCommandQueue)(void *, void *);
    HRESULT (*GetVulkanResourceInfo1)(void *, void *resource, std::uint64_t *handle, std::uint64_t *offset,
                                      VkFormat *format);
    HRESULT (*CreateInteropCommandQueue)(void *, const void *, std::uint32_t, void **);
    HRESULT (*CreateInteropCommandAllocator)(void *, std::uint32_t, std::uint32_t, void **);
    HRESULT (*BeginVkCommandBufferInterop)(void *, void *command_list, VkCommandBuffer *);
    HRESULT (*EndVkCommandBufferInterop)(void *, void *command_list);
};

struct InteropDevice
{
    const InteropDeviceVtbl *vtbl;
};

// IUnknown, the first three slots of every COM interface.
struct UnknownVtbl
{
    HRESULT (*QueryInterface)(void *, const Guid *, void **);
    std::uint32_t (*AddRef)(void *);
    std::uint32_t (*Release)(void *);
};

UnknownVtbl *unknown_vtbl(void *object) { return *static_cast<UnknownVtbl **>(object); }

struct ResourceDesc
{
    std::uint32_t Dimension;
    std::uint64_t Alignment;
    std::uint64_t Width;
    std::uint32_t Height;
    std::uint16_t DepthOrArraySize;
    std::uint16_t MipLevels;
    std::uint32_t Format;
    std::uint32_t SampleCount, SampleQuality;
    std::uint32_t Layout;
    std::uint32_t Flags;
};

// vkd3d-proton builds ID3D12Resource::GetDesc with the MSVC aggregate-return shape: the
// result goes through a pointer passed after `this`.
using GetDescFunction = ResourceDesc *(*)(void *resource, ResourceDesc *out);
constexpr int resource_get_desc_slot = 10;

constexpr std::uint32_t state_unordered_access = 0x8;
constexpr std::uint32_t state_non_pixel_shader_resource = 0x40;
constexpr std::uint32_t dxgi_format_r32_typeless = 39;
constexpr std::uint32_t dxgi_format_r16_typeless = 53;

// Mirrors of the D3D12 helper structures the game passes; resource members are
// ID3D12Resource pointers where the Vulkan structure has NVSDK_NGX_Resource_VK pointers.
struct D3D12FeatureEvalParams
{
    void *pInColor;
    void *pInOutput;
    float InSharpness;
};

struct D3D12DlssEvalParams
{
    D3D12FeatureEvalParams Feature;
    void *pInDepth;
    void *pInMotionVectors;
    float InJitterOffsetX, InJitterOffsetY;
    NVSDK_NGX_Dimensions InRenderSubrectDimensions;
    int InReset;
    float InMVScaleX, InMVScaleY;
    void *pInTransparencyMask;
    void *pInExposureTexture;
    void *pInBiasCurrentColorMask;
    NVSDK_NGX_Coordinates InColorSubrectBase, InDepthSubrectBase, InMVSubrectBase, InTranslucencySubrectBase,
        InBiasCurrentColorSubrectBase, InOutputSubrectBase;
    float InPreExposure, InExposureScale;
    int InIndicatorInvertXAxis, InIndicatorInvertYAxis;
    void *GBuffer[NVSDK_NGX_GBUFFERTYPE_NUM];
    NVSDK_NGX_ToneMapperType InToneMapperType;
    void *pInMotionVectors3D;
    void *pInIsParticleMask;
    void *pInAnimatedTextureMask;
    void *pInDepthHighRes;
    void *pInPositionViewSpace;
    float InFrameTimeDeltaInMsec;
    void *pInRayTracingHitDistance;
    void *pInMotionVectorsReflections;
};
static_assert(sizeof(D3D12DlssEvalParams) == sizeof(NVSDK_NGX_VK_DLSS_Eval_Params), "eval params layout");
static_assert(sizeof(NVSDK_NGX_DLSS_Create_Params) == 28, "create params layout");

// A view stays cached while the game keeps passing its resource, and is destroyed this many
// evaluations after the last use, when no frame in flight can still reference it.
constexpr std::uint64_t view_retire_after_evaluations = 8;

// One image view per game resource and access mode. The cache holds a reference on the
// resource, so its VkImage cannot be destroyed and its handle reused while a view of it exists.
struct CachedView
{
    void *resource;
    bool storage;
    VkImage image;
    VkImageView view;
    NVSDK_NGX_Resource_VK ngx;
    std::uint64_t last_use;
};

struct Feature
{
    NVSDK_NGX_Handle *handle;
    std::vector<CachedView> views;
    std::uint64_t evaluations;
};

std::mutex lock;
InteropDevice *interop;
VkInstance vk_instance;
VkPhysicalDevice vk_physical_device;
VkDevice vk_device;
PFN_vkGetInstanceProcAddr get_instance_proc_addr;
PFN_vkGetDeviceProcAddr get_device_proc_addr;
PFN_vkCreateImageView create_image_view;
PFN_vkDestroyImageView destroy_image_view;
PFN_vkCmdPipelineBarrier cmd_pipeline_barrier;

void log(const char *format, ...)
{
    char line[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    fprintf(stderr, "[NvNgxWrapper] %s\n", line);
    fflush(stderr);
}

void ngx_log(const char *message, NVSDK_NGX_Logging_Level, NVSDK_NGX_Feature)
{
    std::size_t length = strlen(message);
    fprintf(stderr, "[NGX] %s%s", message, length && message[length - 1] == '\n' ? "" : "\n");
}

std::wstring widen(const std::string &text)
{
    std::wstring wide;
    for (unsigned char c : text)
        wide.push_back(c);
    return wide;
}

std::string data_path(const char16_t *requested)
{
    std::string path;
    for (const char16_t *c = requested; c && *c; c++)
        path.push_back(*c < 0x80 ? char(*c) : '_');
    if (!path.empty() && path != ".")
        return path;
    // The game asks for its working directory, the install folder; NGX's logs and caches go
    // to the user's cache directory instead.
    const char *cache = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    std::string base = cache && *cache ? cache : home && *home ? std::string(home) + "/.cache" : ".";
    path = base + "/SpaceEngineers2";
    mkdir(path.c_str(), 0700);
    path += "/NGX";
    mkdir(path.c_str(), 0700);
    return path;
}

std::string library_directory()
{
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void *>(&library_directory), &info) || !info.dli_fname)
        return ".";
    std::string path = info.dli_fname;
    std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? "." : path.substr(0, slash);
}

// Where NGX looks for the DLSS runtime (libnvidia-ngx-dlss.so.<version>): the directories in
// SE2_DLSS_PATH, then the directory of this library.
std::vector<std::wstring> feature_directories()
{
    std::vector<std::wstring> directories;
    if (const char *list = getenv("SE2_DLSS_PATH"))
        for (const char *start = list; *start;)
        {
            const char *end = strchr(start, ':');
            std::size_t length = end ? std::size_t(end - start) : strlen(start);
            if (length)
                directories.push_back(widen(std::string(start, length)));
            start += length + (end ? 1 : 0);
        }
    directories.push_back(widen(library_directory()));
    return directories;
}

bool is_depth(VkFormat format)
{
    return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_X8_D24_UNORM_PACK32 || format == VK_FORMAT_D32_SFLOAT
        || format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT
        || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

bool has_stencil(VkFormat format)
{
    return format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT
        || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

// Index into Feature::views, which may grow while the inputs of one evaluation are looked up.
constexpr int no_view = -1;

int find_or_create_view(Feature &feature, void *resource, bool storage)
{
    for (std::size_t i = 0; i < feature.views.size(); i++)
        if (feature.views[i].resource == resource && feature.views[i].storage == storage)
        {
            feature.views[i].last_use = feature.evaluations;
            return int(i);
        }

    std::uint64_t handle = 0, offset = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    if (interop->vtbl->GetVulkanResourceInfo1(interop, resource, &handle, &offset, &format) < 0 || !handle)
        return no_view;
    ResourceDesc desc{};
    reinterpret_cast<GetDescFunction const *>(*static_cast<void ***>(resource))[resource_get_desc_slot](resource, &desc);
    // vkd3d-proton stores colour R32 and R16 typeless images as UINT; the game's typeless
    // inputs hold floats.
    if (desc.Format == dxgi_format_r32_typeless && format == VK_FORMAT_R32_UINT)
        format = VK_FORMAT_R32_SFLOAT;
    else if (desc.Format == dxgi_format_r16_typeless && format == VK_FORMAT_R16_UINT)
        format = VK_FORMAT_R16_SFLOAT;

    VkImage image = reinterpret_cast<VkImage>(handle);
    VkImageSubresourceRange range{is_depth(format) ? VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT)
                                                   : VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),
                                  0, 1, 0, 1};
    VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, nullptr,
                                     storage ? VkImageUsageFlags(VK_IMAGE_USAGE_STORAGE_BIT)
                                             : VkImageUsageFlags(VK_IMAGE_USAGE_SAMPLED_BIT)};
    VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &usage, 0, image, VK_IMAGE_VIEW_TYPE_2D,
                               format, {}, range};
    VkImageView view = VK_NULL_HANDLE;
    if (create_image_view(vk_device, &info, nullptr, &view) != VK_SUCCESS)
        return no_view;
    unknown_vtbl(resource)->AddRef(resource);
    feature.views.push_back({resource, storage, image, view,
                             NVSDK_NGX_Create_ImageView_Resource_VK(view, image, range, format, unsigned(desc.Width),
                                                                    desc.Height, storage),
                             feature.evaluations});
    return int(feature.views.size() - 1);
}

void retire_views(Feature &feature, bool all)
{
    std::size_t kept = 0;
    for (CachedView &cached : feature.views)
    {
        if (all || feature.evaluations - cached.last_use >= view_retire_after_evaluations)
        {
            destroy_image_view(vk_device, cached.view, nullptr);
            unknown_vtbl(cached.resource)->Release(cached.resource);
        }
        else
            feature.views[kept++] = cached;
    }
    feature.views.resize(kept);
}

// NGX expects GENERAL layouts; the game's resources are in the layouts their D3D12 states map to.
void transition(VkCommandBuffer command_buffer, const Feature &feature, const int *views, const VkImageLayout *layouts,
                int count, bool to_general)
{
    VkImageMemoryBarrier barriers[8];
    std::uint32_t barrier_count = 0;
    for (int i = 0; i < count; i++)
    {
        if (views[i] == no_view || layouts[i] == VK_IMAGE_LAYOUT_GENERAL)
            continue;
        const CachedView &cached = feature.views[views[i]];
        const NVSDK_NGX_ImageViewInfo_VK &info = cached.ngx.Resource.ImageViewInfo;
        VkImageMemoryBarrier &barrier = barriers[barrier_count++];
        barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.oldLayout = to_general ? layouts[i] : VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = to_general ? VK_IMAGE_LAYOUT_GENERAL : layouts[i];
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = cached.image;
        barrier.subresourceRange = info.SubresourceRange;
        if (has_stencil(info.Format))
            barrier.subresourceRange.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT,
                           VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    cmd_pipeline_barrier(command_buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
                         &memory, 0, nullptr, barrier_count, barrier_count ? barriers : nullptr);
}

void release_interop()
{
    if (interop)
        interop->vtbl->Release(interop);
    interop = nullptr;
}

bool load_vulkan()
{
    static void *vulkan = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    get_instance_proc_addr =
        vulkan ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vulkan, "vkGetInstanceProcAddr")) : nullptr;
    get_device_proc_addr = get_instance_proc_addr ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
                                                        get_instance_proc_addr(vk_instance, "vkGetDeviceProcAddr"))
                                                  : nullptr;
    if (!get_device_proc_addr)
        return false;
    create_image_view = reinterpret_cast<PFN_vkCreateImageView>(get_device_proc_addr(vk_device, "vkCreateImageView"));
    destroy_image_view =
        reinterpret_cast<PFN_vkDestroyImageView>(get_device_proc_addr(vk_device, "vkDestroyImageView"));
    cmd_pipeline_barrier =
        reinterpret_cast<PFN_vkCmdPipelineBarrier>(get_device_proc_addr(vk_device, "vkCmdPipelineBarrier"));
    return create_image_view && destroy_image_view && cmd_pipeline_barrier;
}

void check_device_extensions(const NVSDK_NGX_FeatureDiscoveryInfo &discovery)
{
    std::uint32_t count = 0;
    interop->vtbl->GetDeviceExtensions(interop, &count, nullptr);
    std::vector<const char *> enabled(count);
    interop->vtbl->GetDeviceExtensions(interop, &count, enabled.data());

    std::uint32_t required = 0;
    VkExtensionProperties *required_extensions = nullptr;
    if (NVSDK_NGX_FAILED(NVSDK_NGX_VULKAN_GetFeatureDeviceExtensionRequirements(
            vk_instance, vk_physical_device, &discovery, &required, &required_extensions)))
        return;
    for (std::uint32_t i = 0; i < required; i++)
    {
        const char *name = required_extensions[i].extensionName;
        // Core since Vulkan 1.2, so vkd3d-proton does not list it as an extension.
        bool found = !strcmp(name, "VK_KHR_buffer_device_address");
        for (const char *extension : enabled)
            found |= !strcmp(extension, name);
        if (!found)
            log("vkd3d-proton did not enable %s, which DLSS requires", name);
    }
}

} // namespace

EXPORT std::size_t NgxSizeOfDlssCreateParams() { return sizeof(NVSDK_NGX_DLSS_Create_Params); }
EXPORT std::size_t NgxSizeOfDlssEvalParams() { return sizeof(D3D12DlssEvalParams); }

EXPORT NVSDK_NGX_Result NgxD3D12Init(const char *project_id, int engine_type, const char *engine_version,
                                     const char16_t *app_data_path, void *device)
{
    std::lock_guard<std::mutex> guard(lock);
    if (interop)
        return NVSDK_NGX_Result_FAIL_FeatureAlreadyExists;
    if (!device)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    void *object = nullptr;
    if (unknown_vtbl(device)->QueryInterface(device, &iid_interop_device1, &object) < 0 || !object)
    {
        log("the D3D12 device is not a vkd3d-proton device with ID3D12DXVKInteropDevice1");
        return NVSDK_NGX_Result_FAIL_PlatformError;
    }
    interop = static_cast<InteropDevice *>(object);
    interop->vtbl->GetVulkanHandles(interop, &vk_instance, &vk_physical_device, &vk_device);
    if (!load_vulkan())
    {
        log("Vulkan entry points are unavailable");
        release_interop();
        return NVSDK_NGX_Result_FAIL_PlatformError;
    }

    std::string data = data_path(app_data_path);
    std::wstring wide_data = widen(data);
    std::vector<std::wstring> directories = feature_directories();
    std::vector<const wchar_t *> paths;
    for (const std::wstring &directory : directories)
        paths.push_back(directory.c_str());
    NVSDK_NGX_FeatureCommonInfo common{};
    common.PathListInfo.Path = paths.data();
    common.PathListInfo.Length = unsigned(paths.size());
    // NGX writes its log files to the data path either way; SE2_NGX_LOG=1 (or verbose) also
    // echoes them to stderr.
    const char *logging = getenv("SE2_NGX_LOG");
    if (logging && *logging && strcmp(logging, "0"))
    {
        common.LoggingInfo.LoggingCallback = ngx_log;
        common.LoggingInfo.MinimumLoggingLevel =
            !strcmp(logging, "verbose") ? NVSDK_NGX_LOGGING_LEVEL_VERBOSE : NVSDK_NGX_LOGGING_LEVEL_ON;
    }

    NVSDK_NGX_FeatureDiscoveryInfo discovery{};
    discovery.SDKVersion = NVSDK_NGX_Version_API;
    discovery.FeatureID = NVSDK_NGX_Feature_SuperSampling;
    discovery.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id;
    discovery.Identifier.v.ProjectDesc.ProjectId = project_id;
    discovery.Identifier.v.ProjectDesc.EngineType = NVSDK_NGX_EngineType(engine_type);
    discovery.Identifier.v.ProjectDesc.EngineVersion = engine_version;
    discovery.ApplicationDataPath = wide_data.c_str();
    discovery.FeatureInfo = &common;
    check_device_extensions(discovery);

    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Init_with_ProjectID(
        project_id, NVSDK_NGX_EngineType(engine_type), engine_version, wide_data.c_str(), vk_instance,
        vk_physical_device, vk_device, get_instance_proc_addr, get_device_proc_addr, &common, NVSDK_NGX_Version_API);
    log("NGX Vulkan init: 0x%08x (data %s)", unsigned(result), data.c_str());
    if (NVSDK_NGX_FAILED(result))
        release_interop();
    return result;
}

EXPORT NVSDK_NGX_Result NgxD3D12Shutdown(void *)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_Shutdown1(vk_device);
    release_interop();
    return result;
}

EXPORT NVSDK_NGX_Result NgxD3D12GetCapabilityParameters(NVSDK_NGX_Parameter **parameters)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    return NVSDK_NGX_VULKAN_GetCapabilityParameters(parameters);
}

EXPORT NVSDK_NGX_Result NgxD3D12AllocateParameters(NVSDK_NGX_Parameter **parameters)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    return NVSDK_NGX_VULKAN_AllocateParameters(parameters);
}

EXPORT NVSDK_NGX_Result NgxD3D12DestroyParameters(NVSDK_NGX_Parameter *parameters)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    return NVSDK_NGX_VULKAN_DestroyParameters(parameters);
}

EXPORT NVSDK_NGX_Result NgxParameterGetI(NVSDK_NGX_Parameter *parameters, const char *name, int *value)
{
    if (!parameters || !name || !value)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    return NVSDK_NGX_Parameter_GetI(parameters, name, value);
}

EXPORT NVSDK_NGX_Result NgxDlssGetOptimalSettings(NVSDK_NGX_Parameter *capabilities, unsigned width, unsigned height,
                                                  int quality, unsigned *optimal_width, unsigned *optimal_height,
                                                  unsigned *max_width, unsigned *max_height, unsigned *min_width,
                                                  unsigned *min_height)
{
    if (!capabilities)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    float sharpness = 0;
    return NGX_DLSS_GET_OPTIMAL_SETTINGS(capabilities, width, height, NVSDK_NGX_PerfQuality_Value(quality),
                                         optimal_width, optimal_height, max_width, max_height, min_width, min_height,
                                         &sharpness);
}

EXPORT NVSDK_NGX_Result NgxD3D12CreateDlss(void *command_list, unsigned creation_node_mask,
                                           unsigned visibility_node_mask, Feature **handle,
                                           NVSDK_NGX_Parameter *parameters, NVSDK_NGX_DLSS_Create_Params *create)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!handle || !create)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    *handle = nullptr;
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    if (interop->vtbl->BeginVkCommandBufferInterop(interop, command_list, &command_buffer) < 0 || !command_buffer)
        return NVSDK_NGX_Result_FAIL_PlatformError;
    NVSDK_NGX_Handle *ngx = nullptr;
    NVSDK_NGX_Result result = NGX_VULKAN_CREATE_DLSS_EXT1(vk_device, command_buffer, creation_node_mask,
                                                          visibility_node_mask, &ngx, parameters, create);
    interop->vtbl->EndVkCommandBufferInterop(interop, command_list);
    log("DLSS create %ux%u -> %ux%u quality %d flags 0x%x: 0x%08x", create->Feature.InWidth, create->Feature.InHeight,
        create->Feature.InTargetWidth, create->Feature.InTargetHeight, create->Feature.InPerfQualityValue,
        create->InFeatureCreateFlags, unsigned(result));
    if (NVSDK_NGX_SUCCEED(result))
    {
        *handle = new Feature{ngx, {}, 0};
        (*handle)->views.reserve(8);
    }
    return result;
}

EXPORT NVSDK_NGX_Result NgxD3D12EvaluateDlss(void *command_list, Feature *feature, NVSDK_NGX_Parameter *parameters,
                                             const D3D12DlssEvalParams *in)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!interop)
        return NVSDK_NGX_Result_FAIL_NotInitialized;
    if (!feature || !in)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    feature->evaluations++;
    retire_views(*feature, false);

    enum { color, output, depth, motion, exposure, bias, count };
    struct
    {
        void *resource;
        std::uint32_t state;
        bool storage;
    } const inputs[count] = {
        {in->Feature.pInColor, state_non_pixel_shader_resource, false},
        {in->Feature.pInOutput, state_unordered_access, true},
        {in->pInDepth, state_non_pixel_shader_resource, false},
        {in->pInMotionVectors, state_non_pixel_shader_resource, false},
        {in->pInExposureTexture, state_non_pixel_shader_resource, false},
        {in->pInBiasCurrentColorMask, state_non_pixel_shader_resource, false},
    };
    int views[count];
    VkImageLayout layouts[count] = {};
    for (int i = 0; i < count; i++)
    {
        views[i] = no_view;
        if (!inputs[i].resource)
            continue;
        views[i] = find_or_create_view(*feature, inputs[i].resource, inputs[i].storage);
        if (views[i] == no_view)
            return NVSDK_NGX_Result_FAIL_InvalidParameter;
        interop->vtbl->GetVulkanImageLayout(interop, inputs[i].resource, inputs[i].state, &layouts[i]);
    }

    NVSDK_NGX_VK_DLSS_Eval_Params eval{};
    memcpy(&eval, in, sizeof eval);
    // Only the inputs bound below are passed on; the rest would be D3D12 pointers.
    for (NVSDK_NGX_Resource_VK *&attribute : eval.GBufferSurface.pInAttrib)
        attribute = nullptr;
    eval.pInTransparencyMask = eval.pInMotionVectors3D = eval.pInIsParticleMask = eval.pInAnimatedTextureMask = nullptr;
    eval.pInDepthHighRes = eval.pInPositionViewSpace = eval.pInRayTracingHitDistance =
        eval.pInMotionVectorsReflections = nullptr;
    auto bind = [&](int i) { return views[i] == no_view ? nullptr : &feature->views[views[i]].ngx; };
    eval.Feature.pInColor = bind(color);
    eval.Feature.pInOutput = bind(output);
    eval.pInDepth = bind(depth);
    eval.pInMotionVectors = bind(motion);
    eval.pInExposureTexture = bind(exposure);
    eval.pInBiasCurrentColorMask = bind(bias);

    VkCommandBuffer command_buffer = VK_NULL_HANDLE;
    if (interop->vtbl->BeginVkCommandBufferInterop(interop, command_list, &command_buffer) < 0 || !command_buffer)
        return NVSDK_NGX_Result_FAIL_PlatformError;
    transition(command_buffer, *feature, views, layouts, count, true);
    NVSDK_NGX_Result result = NGX_VULKAN_EVALUATE_DLSS_EXT(command_buffer, feature->handle, parameters, &eval);
    transition(command_buffer, *feature, views, layouts, count, false);
    interop->vtbl->EndVkCommandBufferInterop(interop, command_list);
    if (NVSDK_NGX_FAILED(result) && feature->evaluations < 4)
        log("DLSS evaluate failed: 0x%08x", unsigned(result));
    return result;
}

EXPORT NVSDK_NGX_Result NgxD3D12ReleaseFeature(Feature *feature)
{
    std::lock_guard<std::mutex> guard(lock);
    if (!feature)
        return NVSDK_NGX_Result_FAIL_InvalidParameter;
    NVSDK_NGX_Result result = NVSDK_NGX_VULKAN_ReleaseFeature(feature->handle);
    std::size_t views = feature->views.size();
    if (vk_device && destroy_image_view)
        retire_views(*feature, true);
    log("DLSS release after %llu evaluations, %zu cached views: 0x%08x", (unsigned long long)feature->evaluations,
        views, unsigned(result));
    delete feature;
    return result;
}

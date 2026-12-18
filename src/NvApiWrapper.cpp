// Linux replacement for Space Engineers 2's NvApiWrapper.dll, answering the same exports from
// NVML (libnvidia-ml.so.1, part of the NVIDIA driver). Without NVML every export reports
// failure, which the game treats as "no NVAPI".
#include <dlfcn.h>

#include <cstdio>
#include <cstring>
#include <mutex>

#define EXPORT extern "C" __attribute__((visibility("default")))

namespace {

using nvml_return = int;
using nvml_device = struct nvml_device_st *;
constexpr nvml_return nvml_success = 0;
constexpr int nvml_clock_sm = 1;
constexpr int nvml_clock_id_customer_boost_max = 3;

struct Nvml
{
    nvml_return (*init)();
    nvml_return (*system_get_driver_version)(char *, unsigned);
    nvml_return (*system_get_nvml_version)(char *, unsigned);
    nvml_return (*device_get_count)(unsigned *);
    nvml_return (*device_get_handle_by_index)(unsigned, nvml_device *);
    nvml_return (*device_get_name)(nvml_device, char *, unsigned);
    nvml_return (*device_get_num_gpu_cores)(nvml_device, unsigned *);
    nvml_return (*device_get_max_clock_info)(nvml_device, int, unsigned *);
    nvml_return (*device_get_clock)(nvml_device, int, int, unsigned *);
    nvml_return (*device_get_architecture)(nvml_device, unsigned *);
    const char *(*error_string)(nvml_return);
};

Nvml nvml;
int status = -1; // NVAPI_ERROR until load() succeeds
char status_text[128] = "NVAPI_ERROR: NVML not loaded";
char driver_text[96] = "<Unknown>";
char version_text[96] = "NVML <Unknown>";
unsigned driver_version = 0xFFFFFFFFu;
std::once_flag once;

template <typename T>
bool bind(void *library, T &slot, const char *name)
{
    slot = reinterpret_cast<T>(dlsym(library, name));
    return slot != nullptr;
}

void load()
{
    void *library = dlopen("libnvidia-ml.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        snprintf(status_text, sizeof status_text, "NVAPI_LIBRARY_NOT_FOUND: %s", dlerror());
        return;
    }
    bool required = bind(library, nvml.init, "nvmlInit_v2")
        && bind(library, nvml.system_get_driver_version, "nvmlSystemGetDriverVersion")
        && bind(library, nvml.device_get_count, "nvmlDeviceGetCount_v2")
        && bind(library, nvml.device_get_handle_by_index, "nvmlDeviceGetHandleByIndex_v2")
        && bind(library, nvml.device_get_name, "nvmlDeviceGetName")
        && bind(library, nvml.error_string, "nvmlErrorString");
    bind(library, nvml.system_get_nvml_version, "nvmlSystemGetNVMLVersion");
    bind(library, nvml.device_get_num_gpu_cores, "nvmlDeviceGetNumGpuCores");
    bind(library, nvml.device_get_max_clock_info, "nvmlDeviceGetMaxClockInfo");
    bind(library, nvml.device_get_clock, "nvmlDeviceGetClock");
    bind(library, nvml.device_get_architecture, "nvmlDeviceGetArchitecture");
    if (!required)
    {
        snprintf(status_text, sizeof status_text, "NVAPI_LIBRARY_NOT_FOUND: NVML is missing required exports");
        return;
    }
    nvml_return result = nvml.init();
    if (result != nvml_success)
    {
        snprintf(status_text, sizeof status_text, "NVAPI_NVIDIA_DEVICE_NOT_FOUND: nvmlInit failed: %s",
                 nvml.error_string(result));
        return;
    }
    char text[80] = {};
    if (nvml.system_get_driver_version(text, sizeof text) == nvml_success)
    {
        unsigned major = 0, minor = 0;
        if (sscanf(text, "%u.%u", &major, &minor) == 2)
            driver_version = major * 100 + minor % 100;
        snprintf(driver_text, sizeof driver_text, "%s", text);
    }
    if (nvml.system_get_nvml_version && nvml.system_get_nvml_version(text, sizeof text) == nvml_success)
        snprintf(version_text, sizeof version_text, "NVML %s (Linux)", text);
    status = 0;
    snprintf(status_text, sizeof status_text, "NVAPI_OK");
}

void ensure_loaded() { std::call_once(once, load); }

// NVML architecture to NV_GPU_ARCHITECTURE_ID, the value the game's teraflops factor is keyed on.
unsigned architecture_id(unsigned nvml_architecture)
{
    switch (nvml_architecture)
    {
    case 2: return 0x110; // Kepler
    case 3: return 0x120; // Maxwell
    case 4: return 0x130; // Pascal
    case 5: return 0x140; // Volta
    case 6: return 0x160; // Turing
    case 7: return 0x170; // Ampere
    case 8: return 0x190; // Ada
    case 9: return 0x180; // Hopper
    case 10: return 0x1B0; // Blackwell
    default: return nvml_architecture > 10 ? 0x1B0 : 0;
    }
}

// FP32 lanes per SM, to turn NVML's core count into an SM count; from Turing on there is one
// RT core per SM, and the game only checks that the count is not zero.
unsigned cores_per_sm(unsigned nvml_architecture)
{
    switch (nvml_architecture)
    {
    case 6: return 64;
    case 9: return 128;
    default: return nvml_architecture >= 7 ? 128 : 0;
    }
}

bool query(nvml_device device, float *flops, unsigned *rt_cores, unsigned *architecture)
{
    unsigned cores = 0, clock = 0, nvml_architecture = 0;
    if (nvml.device_get_num_gpu_cores)
        nvml.device_get_num_gpu_cores(device, &cores);
    if (nvml.device_get_architecture)
        nvml.device_get_architecture(device, &nvml_architecture);
    // NVAPI's figure uses the rated boost clock, which is NVML's customer boost maximum; the
    // maximum SM clock is the fallback.
    if (!nvml.device_get_clock
        || nvml.device_get_clock(device, nvml_clock_sm, nvml_clock_id_customer_boost_max, &clock) != nvml_success
        || clock == 0)
        if (nvml.device_get_max_clock_info)
            nvml.device_get_max_clock_info(device, nvml_clock_sm, &clock);
    unsigned per_sm = cores_per_sm(nvml_architecture);
    if (flops)
        *flops = cores && clock ? cores * 2.0f * clock / 1.0e6f : 0.0f;
    if (rt_cores)
        *rt_cores = per_sm ? cores / per_sm : 0;
    if (architecture)
        *architecture = architecture_id(nvml_architecture);
    return cores != 0 || nvml_architecture != 0;
}

unsigned device_count()
{
    unsigned count = 0;
    return status == 0 && nvml.device_get_count(&count) == nvml_success ? count : 0;
}

} // namespace

EXPORT void NOP() { ensure_loaded(); }
EXPORT int GetNvApiStatus() { ensure_loaded(); return status; }
EXPORT const char *GetNvApiStatusString() { ensure_loaded(); return status_text; }
EXPORT const char *GetNvApiVersionString() { ensure_loaded(); return version_text; }
EXPORT const char *GetDriverVersionAndBranchString() { ensure_loaded(); return driver_text; }
EXPORT unsigned GetDriverVersion() { ensure_loaded(); return driver_version; }

// The managed declarations marshal these results as a 4-byte BOOL. Linux has no adapter LUID
// (DXVK reports a synthetic one), so a LUID only resolves when a single NVIDIA GPU is present.
EXPORT int TryGetGpuInfoByLuid(int, unsigned, float *flops, unsigned *rt_cores, unsigned *architecture)
{
    ensure_loaded();
    nvml_device device;
    return device_count() == 1 && nvml.device_get_handle_by_index(0, &device) == nvml_success
        && query(device, flops, rt_cores, architecture);
}

EXPORT int TryGetGpuInfoByAdapterName(const char *adapter_name, float *flops, unsigned *rt_cores,
                                      unsigned *architecture)
{
    ensure_loaded();
    if (!adapter_name)
        return false;
    for (unsigned i = 0, count = device_count(); i < count; i++)
    {
        nvml_device device;
        char name[96] = {};
        if (nvml.device_get_handle_by_index(i, &device) == nvml_success
            && nvml.device_get_name(device, name, sizeof name) == nvml_success && strcmp(name, adapter_name) == 0)
            return query(device, flops, rt_cores, architecture);
    }
    return false;
}

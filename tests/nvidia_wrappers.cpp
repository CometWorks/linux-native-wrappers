// Loads libNvApiWrapper.so and, when given, libNvNgxWrapper.so with dlopen, as the game does,
// and checks the paths that must fail cleanly on any machine: no NVIDIA driver, a D3D12
// device that is not vkd3d-proton, and calls before or without initialization. On a machine
// with an NVIDIA driver the NvApi exports must report the driver consistently instead.
//
// Usage: nvidia_wrappers_test <libNvApiWrapper.so> [libNvNgxWrapper.so]
#include <dlfcn.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

int failures;

void check(bool condition, const char *what)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

template <typename Function>
Function symbol(void *library, const char *name)
{
    auto function = reinterpret_cast<Function>(dlsym(library, name));
    if (!function)
    {
        std::fprintf(stderr, "FAIL: missing export %s\n", name);
        failures++;
    }
    return function;
}

void test_nvapi(const char *path)
{
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        std::fprintf(stderr, "FAIL: dlopen %s: %s\n", path, dlerror());
        failures++;
        return;
    }
    auto nop = symbol<void (*)()>(library, "NOP");
    auto status = symbol<int (*)()>(library, "GetNvApiStatus");
    auto status_string = symbol<const char *(*)()>(library, "GetNvApiStatusString");
    auto version_string = symbol<const char *(*)()>(library, "GetNvApiVersionString");
    auto driver_string = symbol<const char *(*)()>(library, "GetDriverVersionAndBranchString");
    auto driver_version = symbol<unsigned (*)()>(library, "GetDriverVersion");
    auto by_luid = symbol<int (*)(int, unsigned, float *, unsigned *, unsigned *)>(library, "TryGetGpuInfoByLuid");
    auto by_name = symbol<int (*)(const char *, float *, unsigned *, unsigned *)>(library, "TryGetGpuInfoByAdapterName");
    if (failures)
        return;

    nop();
    bool available = status() == 0;
    std::printf("NvApi: %s, driver %s, %s\n", status_string(), driver_string(), version_string());
    check(status_string() && version_string() && driver_string(), "NvApi strings are never null");
    check(available == (std::strcmp(status_string(), "NVAPI_OK") == 0), "status and status string agree");
    check(available == (driver_version() != 0xFFFFFFFFu), "driver version is known exactly when NVML loaded");

    float flops = -1;
    unsigned rt_cores = 1, architecture = 1;
    check(!by_name(nullptr, &flops, &rt_cores, &architecture), "a null adapter name matches nothing");
    check(!by_name("Not a GPU", &flops, &rt_cores, &architecture), "an unknown adapter name matches nothing");
    if (!available)
        check(!by_luid(0, 0, &flops, &rt_cores, &architecture), "no LUID resolves without NVML");
}

void test_ngx(const char *path)
{
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library)
    {
        std::fprintf(stderr, "FAIL: dlopen %s: %s\n", path, dlerror());
        failures++;
        return;
    }
    using Result = std::uint32_t;
    auto size_create = symbol<std::size_t (*)()>(library, "NgxSizeOfDlssCreateParams");
    auto size_evaluate = symbol<std::size_t (*)()>(library, "NgxSizeOfDlssEvalParams");
    auto init = symbol<Result (*)(const char *, int, const char *, const char16_t *, void *)>(library, "NgxD3D12Init");
    auto shutdown = symbol<Result (*)(void *)>(library, "NgxD3D12Shutdown");
    auto capabilities = symbol<Result (*)(void **)>(library, "NgxD3D12GetCapabilityParameters");
    auto allocate = symbol<Result (*)(void **)>(library, "NgxD3D12AllocateParameters");
    auto destroy = symbol<Result (*)(void *)>(library, "NgxD3D12DestroyParameters");
    auto get_int = symbol<Result (*)(void *, const char *, int *)>(library, "NgxParameterGetI");
    auto optimal = symbol<Result (*)(void *, unsigned, unsigned, int, unsigned *, unsigned *, unsigned *, unsigned *,
                                     unsigned *, unsigned *)>(library, "NgxDlssGetOptimalSettings");
    auto create = symbol<Result (*)(void *, unsigned, unsigned, void **, void *, void *)>(library, "NgxD3D12CreateDlss");
    auto evaluate = symbol<Result (*)(void *, void *, void *, const void *)>(library, "NgxD3D12EvaluateDlss");
    auto release = symbol<Result (*)(void *)>(library, "NgxD3D12ReleaseFeature");
    if (failures)
        return;

    constexpr Result invalid_parameter = 0xBAD00005, platform_error = 0xBAD00002, not_initialized = 0xBAD00007;
    // Unsafe.SizeOf of the game's NgxDlssCreateParams and NgxD3D12DlssEvalParams.
    check(size_create() == 28, "create params size matches the game");
    check(size_evaluate() == 368, "eval params size matches the game");

    // A COM object whose QueryInterface knows no interface, like a D3D12 device that is not
    // vkd3d-proton's.
    struct Unknown
    {
        static std::int32_t query_interface(void *, const void *, void **out)
        {
            *out = nullptr;
            return std::int32_t(0x80004002); // E_NOINTERFACE
        }
        static std::uint32_t add_ref(void *) { return 1; }
        static std::uint32_t release(void *) { return 1; }
    };
    void *vtable[] = {reinterpret_cast<void *>(&Unknown::query_interface), reinterpret_cast<void *>(&Unknown::add_ref),
                      reinterpret_cast<void *>(&Unknown::release)};
    void *device = vtable;
    void *not_vkd3d = &device;

    const char *project = "00000000-0000-0000-0000-000000000000";
    check(init(project, 0, "1.0", u".", nullptr) == invalid_parameter, "init without a device");
    check(init(project, 0, "1.0", u".", not_vkd3d) == platform_error, "init on a device without the interop interface");
    check(shutdown(not_vkd3d) == not_initialized, "shutdown before init");

    void *parameters = reinterpret_cast<void *>(1);
    check(capabilities(&parameters) == not_initialized, "capability parameters before init");
    check(allocate(&parameters) == not_initialized, "parameter allocation before init");
    check(destroy(nullptr) == not_initialized, "parameter destruction before init");
    int value = 0;
    check(get_int(nullptr, "SuperSampling.Available", &value) == invalid_parameter, "parameter read without a map");
    unsigned size[6] = {};
    check(optimal(nullptr, 1920, 1080, 1, &size[0], &size[1], &size[2], &size[3], &size[4], &size[5])
              == invalid_parameter,
          "optimal settings without a capability map");

    unsigned char create_params[28] = {};
    void *feature = reinterpret_cast<void *>(1);
    check(create(nullptr, 1, 1, &feature, nullptr, create_params) == not_initialized && !feature,
          "feature creation before init");
    unsigned char eval_params[368] = {};
    check(evaluate(nullptr, nullptr, nullptr, eval_params) == not_initialized, "evaluation before init");
    check(release(nullptr) == invalid_parameter, "releasing no feature");
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 3)
    {
        std::fprintf(stderr, "usage: %s <libNvApiWrapper.so> [libNvNgxWrapper.so]\n", argv[0]);
        return 2;
    }
    test_nvapi(argv[1]);
    if (argc == 3)
        test_ngx(argv[2]);
    if (failures)
        return 1;
    std::printf("NVIDIA wrappers OK\n");
    return 0;
}

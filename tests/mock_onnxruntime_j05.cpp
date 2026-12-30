#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define MOCK_ORT_EXPORT extern "C" __declspec(dllexport)
#define MOCK_ORT_CALL WINAPI
#else
#define MOCK_ORT_EXPORT extern "C"
#define MOCK_ORT_CALL
#endif

namespace {

struct OrtApi {
    std::uint32_t dummy = 1;
};

struct OrtApiBase {
    const OrtApi*(MOCK_ORT_CALL* GetApi)(std::uint32_t version) noexcept;
    const char*(MOCK_ORT_CALL* GetVersionString)() noexcept;
};

const OrtApi gFakeApi{};

const OrtApi* MOCK_ORT_CALL fakeGetApi(std::uint32_t version) noexcept {
    if (version >= 1 && version <= 20) {
        return &gFakeApi;
    }
    return nullptr;
}

const char* MOCK_ORT_CALL fakeGetVersionString() noexcept {
    return "1.20.1";
}

const OrtApiBase gFakeApiBase{&fakeGetApi, &fakeGetVersionString};

}  // namespace

MOCK_ORT_EXPORT const OrtApiBase* MOCK_ORT_CALL OrtGetApiBase() noexcept {
    return &gFakeApiBase;
}

MOCK_ORT_EXPORT void* MOCK_ORT_CALL OrtSessionOptionsAppendExecutionProvider_DML(void*, int) noexcept {
    return nullptr;
}

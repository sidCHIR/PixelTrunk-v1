#include "core/onnx_runtime.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>

#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace iao {

// ---------------------------------------------------------------------------------------------------------------
// Minimal ONNX Runtime C ABI. OrtApi is a table of function pointers whose order never changes between versions
// (new functions are only appended), so the entries are addressed by index. Indexes from onnxruntime_c_api.h.
namespace {

using Status = void;  // OrtStatus*  (null means success)
#ifdef _WIN32
using OrtChar = wchar_t;
#else
using OrtChar = char;
#endif

enum : int {
    kGetErrorMessage = 2,
    kCreateEnv = 3,
    kDisableTelemetryEvents = 6,
    kCreateSession = 7,
    kRun = 9,
    kCreateSessionOptions = 10,
    kSetSessionGraphOptimizationLevel = 23,
    kSetIntraOpNumThreads = 24,
    kSetInterOpNumThreads = 25,
    kSessionGetInputCount = 30,
    kSessionGetOutputCount = 31,
    kSessionGetInputName = 36,
    kSessionGetOutputName = 37,
    kCreateTensorWithDataAsOrtValue = 49,
    kGetTensorMutableData = 51,
    kGetDimensionsCount = 61,
    kGetDimensions = 62,
    kGetTensorTypeAndShape = 65,
    kCreateCpuMemoryInfo = 69,
    kAllocatorFree = 76,
    kGetAllocatorWithDefaultOptions = 78,
    kReleaseEnv = 92,
    kReleaseStatus = 93,
    kReleaseMemoryInfo = 94,
    kReleaseSession = 95,
    kReleaseValue = 96,
    kReleaseTensorTypeAndShapeInfo = 99,
    kReleaseSessionOptions = 100,
};
constexpr int kElemFloat = 1;
constexpr int kElemInt64 = 7;

struct OrtApiBase {
    const void* (*GetApi)(std::uint32_t version);
    const char* (*GetVersionString)();
};

template <typename Fn>
Fn fn(const void* api, int index) {
    return reinterpret_cast<Fn>(static_cast<void* const*>(api)[index]);
}

}  // namespace

OnnxRuntime* OnnxRuntime::instance(std::string* error_out) {
    static std::mutex m;
    static OnnxRuntime* rt = nullptr;
    static std::string last_error;
    static bool tried = false;
    std::lock_guard lk(m);
    if (!tried) {
        tried = true;
        auto* candidate = new OnnxRuntime();
        if (candidate->load(&last_error)) rt = candidate;
        else delete candidate;
    }
    if (!rt && error_out) *error_out = last_error;
    return rt;
}

bool OnnxRuntime::load(std::string* err) {
    const QString dir = QCoreApplication::instance() ? QCoreApplication::applicationDirPath() : QDir::currentPath();
#ifdef _WIN32
    const std::wstring dll = QDir::toNativeSeparators(QDir(dir).filePath(QStringLiteral("onnxruntime.dll"))).toStdWString();
    HMODULE h = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) {
        if (err) *err = "onnxruntime.dll was not found next to PixelTrunk.exe (or the Microsoft Visual C++ runtime is missing).";
        return false;
    }
    lib_ = h;
    auto getBase = reinterpret_cast<const OrtApiBase* (*)()>(reinterpret_cast<void*>(GetProcAddress(h, "OrtGetApiBase")));
#else
    void* h = nullptr;
    for (const QString& cand : {QDir(dir).filePath(QStringLiteral("lib/libonnxruntime.so.1")), QDir(dir).filePath(QStringLiteral("libonnxruntime.so.1")),
                                QStringLiteral("libonnxruntime.so.1")}) {
        h = dlopen(cand.toUtf8().constData(), RTLD_NOW | RTLD_LOCAL);
        if (h) break;
    }
    if (!h) {
        if (err) *err = "libonnxruntime.so.1 was not found next to PixelTrunk.";
        return false;
    }
    lib_ = h;
    auto getBase = reinterpret_cast<const OrtApiBase* (*)()>(dlsym(h, "OrtGetApiBase"));
#endif
    if (!getBase) {
        if (err) *err = "The ONNX Runtime library is damaged (no OrtGetApiBase).";
        return false;
    }
    const OrtApiBase* base = getBase();
    for (std::uint32_t v = 20; v >= 10 && !api_; --v) api_ = base->GetApi(v);  // every entry used exists since API 10
    if (!api_) {
        if (err) *err = "This ONNX Runtime is too old.";
        return false;
    }
    version_ = base->GetVersionString ? base->GetVersionString() : "?";
    if (!check(fn<Status* (*)(int, const char*, void**)>(api_, kCreateEnv)(3 /*ERROR*/, "PixelTrunk", &env_), err)) return false;
    fn<Status* (*)(const void*)>(api_, kDisableTelemetryEvents)(env_);
    return check(fn<Status* (*)(int, int, void**)>(api_, kCreateCpuMemoryInfo)(0 /*device*/, 0 /*default*/, &cpu_info_), err);
}

bool OnnxRuntime::check(void* status, std::string* err) {
    if (!status) return true;
    if (err) *err = fn<const char* (*)(const void*)>(api_, kGetErrorMessage)(status);
    fn<void (*)(void*)>(api_, kReleaseStatus)(status);
    return false;
}

std::unique_ptr<OnnxRuntime::Session> OnnxRuntime::openSession(const std::wstring& model_path, int threads, std::string* err) {
    void* opts = nullptr;
    if (!check(fn<Status* (*)(void**)>(api_, kCreateSessionOptions)(&opts), err)) return nullptr;
    fn<Status* (*)(void*, int)>(api_, kSetIntraOpNumThreads)(opts, threads);
    fn<Status* (*)(void*, int)>(api_, kSetInterOpNumThreads)(opts, 1);
    fn<Status* (*)(void*, int)>(api_, kSetSessionGraphOptimizationLevel)(opts, 99 /*ORT_ENABLE_ALL*/);
    std::unique_ptr<Session> s(new Session());
    s->rt_ = this;
#ifdef _WIN32
    const std::wstring p = model_path;
#else
    const std::string p = QString::fromStdWString(model_path).toStdString();
#endif
    const bool ok = check(fn<Status* (*)(const void*, const OrtChar*, const void*, void**)>(api_, kCreateSession)(env_, p.c_str(), opts, &s->session_), err);
    fn<void (*)(void*)>(api_, kReleaseSessionOptions)(opts);
    if (!ok) return nullptr;
    void* alloc = nullptr;
    check(fn<Status* (*)(void**)>(api_, kGetAllocatorWithDefaultOptions)(&alloc), nullptr);
    auto names = [&](int count_fn, int name_fn, std::vector<std::string>& out) {
        std::size_t n = 0;
        if (!check(fn<Status* (*)(const void*, std::size_t*)>(api_, count_fn)(s->session_, &n), err)) return false;
        for (std::size_t i = 0; i < n; ++i) {
            char* name = nullptr;
            if (!check(fn<Status* (*)(const void*, std::size_t, void*, char**)>(api_, name_fn)(s->session_, i, alloc, &name), err)) return false;
            out.emplace_back(name);
            fn<Status* (*)(void*, void*)>(api_, kAllocatorFree)(alloc, name);
        }
        return true;
    };
    if (!names(kSessionGetInputCount, kSessionGetInputName, s->inputs_) || !names(kSessionGetOutputCount, kSessionGetOutputName, s->outputs_))
        return nullptr;
    return s;
}

OnnxRuntime::Session::~Session() {
    if (session_) fn<void (*)(void*)>(rt_->api_, kReleaseSession)(session_);
}

bool OnnxRuntime::Session::run(const std::vector<std::pair<std::string, const Tensor*>>& inputs, const std::vector<std::string>& outputs,
                               std::vector<Tensor>& results, std::string* err) {
    const void* api = rt_->api_;
    std::vector<void*> values;
    std::vector<const char*> in_names;
    auto release = [&]() {
        for (void* v : values)
            if (v) fn<void (*)(void*)>(api, kReleaseValue)(v);
    };
    for (const auto& [name, t] : inputs) {
        void* v = nullptr;
        const bool f32 = !t->f32.empty();
        void* data = f32 ? const_cast<float*>(t->f32.data()) : static_cast<void*>(const_cast<std::int64_t*>(t->i64.data()));
        const std::size_t bytes = f32 ? t->f32.size() * sizeof(float) : t->i64.size() * sizeof(std::int64_t);
        if (!rt_->check(fn<Status* (*)(const void*, void*, std::size_t, const std::int64_t*, std::size_t, int, void**)>(api, kCreateTensorWithDataAsOrtValue)(
                            rt_->cpu_info_, data, bytes, t->shape.data(), t->shape.size(), f32 ? kElemFloat : kElemInt64, &v),
                        err)) {
            release();
            return false;
        }
        values.push_back(v);
        in_names.push_back(name.c_str());
    }
    std::vector<const char*> out_names;
    for (const auto& o : outputs) out_names.push_back(o.c_str());
    std::vector<void*> outs(outputs.size(), nullptr);
    const bool ok = rt_->check(fn<Status* (*)(void*, const void*, const char* const*, const void* const*, std::size_t, const char* const*, std::size_t, void**)>(api, kRun)(
                                   session_, nullptr, in_names.data(), values.data(), values.size(), out_names.data(), out_names.size(), outs.data()),
                               err);
    release();
    if (!ok) return false;
    results.clear();
    for (void* o : outs) {
        Tensor t;
        void* info = nullptr;
        std::size_t dims = 0;
        rt_->check(fn<Status* (*)(const void*, void**)>(api, kGetTensorTypeAndShape)(o, &info), nullptr);
        if (info) {
            rt_->check(fn<Status* (*)(const void*, std::size_t*)>(api, kGetDimensionsCount)(info, &dims), nullptr);
            t.shape.resize(dims);
            rt_->check(fn<Status* (*)(const void*, std::int64_t*, std::size_t)>(api, kGetDimensions)(info, t.shape.data(), dims), nullptr);
            fn<void (*)(void*)>(api, kReleaseTensorTypeAndShapeInfo)(info);
        }
        std::size_t count = 1;
        for (auto d : t.shape) count *= static_cast<std::size_t>(std::max<std::int64_t>(d, 0));
        void* data = nullptr;
        rt_->check(fn<Status* (*)(void*, void**)>(api, kGetTensorMutableData)(o, &data), nullptr);
        if (data) t.f32.assign(static_cast<const float*>(data), static_cast<const float*>(data) + count);
        fn<void (*)(void*)>(api, kReleaseValue)(o);
        results.push_back(std::move(t));
    }
    return true;
}

}  // namespace iao

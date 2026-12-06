#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace iao {

// A thin wrapper over the ONNX Runtime C API, loaded at run time (onnxruntime.dll next to the program, or
// libonnxruntime.so.1 on Linux). Nothing links against it, so PixelTrunk starts and works normally when it is
// missing; smart search just reports that it isn't available.
//
// Only the small part of the API PixelTrunk needs is used: create a session from a file, read its input / output
// names, and run float / int64 tensors on the CPU.
class OnnxRuntime {
public:
    // Loads the library once per process. Returns null (with a reason) when it can't be loaded.
    static OnnxRuntime* instance(std::string* error_out = nullptr);
    std::string version() const { return version_; }

    struct Tensor {
        std::vector<std::int64_t> shape;
        std::vector<float> f32;          // element type float
        std::vector<std::int64_t> i64;   // element type int64
    };

    class Session {
    public:
        ~Session();
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;
        const std::vector<std::string>& inputNames() const { return inputs_; }
        const std::vector<std::string>& outputNames() const { return outputs_; }
        // Runs with the given named inputs and returns the requested outputs (float tensors).
        bool run(const std::vector<std::pair<std::string, const Tensor*>>& inputs, const std::vector<std::string>& outputs,
                 std::vector<Tensor>& results, std::string* error_out);

    private:
        friend class OnnxRuntime;
        Session() = default;
        OnnxRuntime* rt_ = nullptr;
        void* session_ = nullptr;
        std::vector<std::string> inputs_;
        std::vector<std::string> outputs_;
    };

    std::unique_ptr<Session> openSession(const std::wstring& model_path, int threads, std::string* error_out);

private:
    OnnxRuntime() = default;
    bool load(std::string* error_out);
    bool check(void* status, std::string* error_out);  // true when status is OK (null)

    void* lib_ = nullptr;
    const void* api_ = nullptr;   // const OrtApi*
    void* env_ = nullptr;
    void* cpu_info_ = nullptr;
    std::string version_;
};

}  // namespace iao

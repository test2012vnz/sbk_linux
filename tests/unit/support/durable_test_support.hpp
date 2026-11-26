#pragma once
#include <sbk_edge/platform/linux/durable_files.hpp>

#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iomanip>
#include <optional>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace file_test {
using namespace sbk::edge::platform;
class TempRoot {
public:
    TempRoot() {
        std::string pattern = (std::filesystem::temp_directory_path() / "sbk-pl06-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) { throw std::runtime_error("temporary root failed"); }
        path = pattern;
    }
    ~TempRoot() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    TempRoot(const TempRoot&) = delete;
    TempRoot& operator=(const TempRoot&) = delete;
    std::filesystem::path path;
};
inline void put(const std::filesystem::path& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); out.close();
    if (!out || ::chmod(path.c_str(), 0600) != 0) { throw std::runtime_error("fixture write failed"); }
}
inline std::string get(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
inline std::string identifier(unsigned value) {
    std::ostringstream out; out << std::hex << std::setfill('0') << std::setw(32) << value; return out.str();
}
inline std::unique_ptr<DurableFiles> files(const std::filesystem::path& root) {
    auto result = sbk::edge::platform::linux::open_durable_files(root);
    if (!result.ok()) { throw std::runtime_error("file adapter open failed"); }
    return std::move(result.files);
}
struct FaultControl {
    std::function<std::optional<FileError>(std::string_view, std::string_view, bool)> fault;
    std::function<void(std::string_view, std::string_view, bool)> observe;
    std::size_t mutations{};
};
class FaultFiles final : public DurableFiles {
public:
    FaultFiles(std::unique_ptr<DurableFiles> inner, std::shared_ptr<FaultControl> control)
        : inner_(std::move(inner)), control_(std::move(control)) {}
    FileResult check_root() override { return call("check", "", [&] { return inner_->check_root(); }); }
    FileResult create_directory(std::string_view p) override { return call("mkdir", p, [&] { return inner_->create_directory(p); }); }
    FileResult write_new(std::string_view p, std::string_view bytes) override { return call("write", p, [&] { return inner_->write_new(p, bytes); }); }
    FileBytes read(std::string_view p, std::size_t max) override { return call("read", p, [&] { return inner_->read(p, max); }); }
    FileResult sync_directory(std::string_view p) override { return call("sync", p, [&] { return inner_->sync_directory(p); }); }
    FileResult publish_directory(std::string_view a, std::string_view b) override { return call("publish", b, [&] { return inner_->publish_directory(a, b); }); }
    FileResult replace_file(std::string_view a, std::string_view b) override { return call("replace", b, [&] { return inner_->replace_file(a, b); }); }
    FileResult remove_file(std::string_view p) override { return call("unlink", p, [&] { return inner_->remove_file(p); }); }
    FileResult remove_directory(std::string_view p) override { return call("rmdir", p, [&] { return inner_->remove_directory(p); }); }
    FileEntries list(std::string_view p, std::size_t max) override { return call("list", p, [&] { return inner_->list(p, max); }); }
    FileSpace space() override { return call("space", "", [&] { return inner_->space(); }); }
private:
    template<class F> auto call(std::string_view method, std::string_view path, F&& fn) -> decltype(fn()) {
        using Result = decltype(fn());
        if (control_->observe) { control_->observe(method, path, false); }
        if (control_->fault) { if (auto e = control_->fault(method, path, false)) { Result r; r.error = *e; return r; } }
        auto r = fn();
        if (r.ok()) {
            if (method == "mkdir" || method == "write" || method == "replace" || method == "publish" || method == "unlink" || method == "rmdir") { ++control_->mutations; }
            if (control_->observe) { control_->observe(method, path, true); }
            if (control_->fault) { if (auto e = control_->fault(method, path, true)) { r.error = *e; } }
        }
        return r;
    }
    std::unique_ptr<DurableFiles> inner_;
    std::shared_ptr<FaultControl> control_;
};
}  // namespace file_test

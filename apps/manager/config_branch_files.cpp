#include <sbk_edge/manager/config_branch_files.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
using platform::FileError;
bool branch_id(std::string_view id) {
    return id.size()==32 && id.find_first_not_of("0123456789abcdef")==id.npos && id.find_first_not_of('0')!=id.npos;
}
class DirectoryFactory final : public BranchFilesFactory {
    struct Layout {FileError error{FileError::none};std::size_t count{};bool found{};};
public:
    DirectoryFactory(std::unique_ptr<platform::DurableFiles> container,std::size_t limit):container_(std::move(container)),limit_(limit) {}
    BranchFilesOpen open(std::string_view id,BranchFilesMode mode) override {
        if (!branch_id(id) || (mode!=BranchFilesMode::create && mode!=BranchFilesMode::existing)) {return {FileError::invalid_path,{}};}
        const auto before=layout(id);if(before.error!=FileError::none) {return {before.error,{}};}
        if (mode==BranchFilesMode::create && before.found) {return {FileError::exists,{}};}
        if (mode==BranchFilesMode::existing && !before.found) {return {FileError::missing,{}};}
        if (mode==BranchFilesMode::create && before.count>=limit_) {return {FileError::limit,{}};}
        auto opened=container_->open_root(id,mode==BranchFilesMode::create?platform::FileRootMode::create:platform::FileRootMode::existing);
        if (!opened.ok() || !opened.files) {return {opened.ok()?FileError::unsupported:opened.error,{}};}
        const auto after=layout(id);if(after.error!=FileError::none || !after.found) {return {after.error==FileError::none?FileError::unsafe:after.error,{}};}
        const auto parent=container_->root_identity();const auto child=opened.files->root_identity();
        if (!parent.ok() || !child.ok()) {return {!parent.ok()?parent.error:child.error,{}};}
        if (!child.identity.inode || child.identity==parent.identity) {return {FileError::unsafe,{}};}
        if (const auto checked=opened.files->check_root();!checked.ok()) {return {checked.error,{}};}
        return {FileError::none,std::move(opened.files)};
    }
private:
    std::unique_ptr<platform::DurableFiles> container_;
    std::size_t limit_;
    Layout layout(std::string_view requested) {
        if (const auto checked=container_->check_root();!checked.ok()) {return {checked.error};}
        auto rows=container_->list("",limit_+1);if(!rows.ok()) {return {rows.error};}
        if (rows.entries.size()>limit_+1) {return {FileError::limit};}
        std::sort(rows.entries.begin(),rows.entries.end(),[](const auto& a,const auto& b){return a.name<b.name;});
        Layout result;bool lock=false;std::string_view previous;
        for(const auto& row:rows.entries) {
            if(row.name==previous) {return {FileError::unsafe};}previous=row.name;
            if(row.name=="owner.lock" && !row.directory) {lock=true;continue;}
            if(!branch_id(row.name) || !row.directory) {return {FileError::unsafe};}
            ++result.count;result.found=result.found || row.name==requested;
        }
        if(!lock) {return {FileError::unsafe};}
        if(result.count>limit_) {return {FileError::limit};}
        if(const auto checked=container_->check_root();!checked.ok()) {return {checked.error};}
        return result;
    }
};
}
std::shared_ptr<BranchFilesFactory> make_config_branch_directory_factory(std::unique_ptr<platform::DurableFiles> container,std::size_t limit) {
    if(!container || !limit || limit>config_branch_directory_hard_limit) {throw std::invalid_argument("branch_directory_options");}
    return std::make_shared<DirectoryFactory>(std::move(container),limit);
}
} // namespace sbk::edge::manager

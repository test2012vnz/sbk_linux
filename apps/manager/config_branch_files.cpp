#include <sbk_edge/manager/config_branch_files.hpp>

#include <algorithm>
#include <ranges>
#include <set>
#include <stdexcept>
#include <utility>

namespace sbk::edge::manager {
namespace {
using platform::FileError;
constexpr std::string_view retiring_suffix=".retiring";
bool branch_id(std::string_view id) {
    return id.size()==32 && id.find_first_not_of("0123456789abcdef")==id.npos && id.find_first_not_of('0')!=id.npos;
}
class DirectoryFactory final : public BranchFilesFactory {
    struct Layout {FileError error{FileError::none};std::size_t count{};bool found{},retiring{};};
public:
    DirectoryFactory(std::unique_ptr<platform::DurableFiles> container,std::size_t limit):container_(std::move(container)),limit_(limit) {}
    BranchFilesOpen open(std::string_view id,BranchFilesMode mode) override {
        if (!branch_id(id) || (mode!=BranchFilesMode::create && mode!=BranchFilesMode::existing)) {return {FileError::invalid_path,{}};}
        const auto before=layout(id);if(before.error!=FileError::none) {return {before.error,{}};}
        if (mode==BranchFilesMode::create && before.found) {return {FileError::exists,{}};}
        if (mode==BranchFilesMode::existing && !before.found) {return {FileError::missing,{}};}
        if (mode==BranchFilesMode::create && before.retiring) {return {FileError::locked,{}};}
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
    BranchDirectoryRetirement measure_retirement(std::string_view id,platform::DurableFiles& child) override {
        if (!branch_id(id)) { return {FileError::invalid_path,{},{},{}}; }
        const auto parent=container_->root_identity();
        const auto root=child.root_identity();
        const auto listing=container_->list("",limit_+1);
        const auto contents=child.list("",directory_entries);
        for (const auto error:{parent.error,root.error,listing.error,contents.error}) {
            if (error!=FileError::none) { return {error,{},{},{}}; }
        }
        const auto* named=find(listing,id);
        const auto* lock=owner_lock(listing);
        const auto* child_lock=owner_lock(contents);
        if (!named||!named->directory||named->identity!=root.identity||!lock||!child_lock||
            root.identity.device!=parent.identity.device||lock->identity.device!=parent.identity.device||
            child_lock->identity.device!=root.identity.device) { return {FileError::unsafe,{},{},{}}; }
        return {FileError::none,parent.identity,lock->identity,{std::string(id),root.identity,child_lock->identity}};
    }
    platform::FileResult reclaim_retired(const storage::ConfigBranchRollover& rollout,
            const storage::ConfigBranchRetiredDirectory& target,storage::FileOperation op) override {
        if (!branch_id(target.branch_id)||std::ranges::find(rollout.pending,target)==rollout.pending.end()) {
            return {FileError::invalid_path};
        }
        return reclaim(rollout.directory,rollout.owner_lock,target,op);
    }
    platform::FileResult reclaim_abandoned(std::string_view id,
            const std::optional<storage::BranchAbandonmentTarget>& pin,storage::FileOperation op) override {
        if(!branch_id(id)){return {FileError::invalid_path};}
        if(pin){return reclaim(pin->container,pin->container_lock,{std::string(id),pin->root,pin->owner_lock},op);}
        try{
            admitted(op);verify(container_->check_root());verify(container_->sync_directory(""));
            const auto rows=container_->list("",limit_+1);verify(rows);
            if(!owner_lock(rows)||find(rows,id)||find(rows,std::string(id)+std::string(retiring_suffix))){return {FileError::unsafe};}
            admitted(op);return {};
        }catch(FileError error){return {error};}catch(...){return {FileError::io};}
    }
private:
    platform::FileResult reclaim(platform::FileNodeId directory,platform::FileNodeId owner_lock_id,
            const storage::ConfigBranchRetiredDirectory& target,storage::FileOperation op) {
        try {
            const auto detached=target.branch_id+std::string(retiring_suffix);
            const auto parent_list=[&] {
                admitted(op);
                const auto root=container_->root_identity(); verify(root);
                auto entries=container_->list("",limit_+1); verify(entries);
                const auto* lock=owner_lock(entries);
                if (root.identity!=directory||!lock||lock->identity!=owner_lock_id) { throw FileError::unsafe; }
                return entries;
            };
            auto parent=parent_list();
            const auto* original=find(parent,target.branch_id);
            const auto* retiring=find(parent,detached);
            if (original&&retiring) { throw FileError::unsafe; }
            if (original) {
                if (!original->directory||original->identity!=target.root) { throw FileError::unsafe; }
                auto child=container_->open_root(target.branch_id,platform::FileRootMode::existing); verify(child);
                if (!child.files) { throw FileError::unsupported; }
                const auto measured=measure_retirement(target.branch_id,*child.files);
                if (measured.error!=FileError::none) { throw measured.error; }
                if (measured.branch!=target) { throw FileError::unsafe; }
                const auto listing=child.files->list("",directory_entries); verify(listing);
                (void)tree(*child.files,listing,target.root.device,op);
                admitted(op);
                verify(container_->publish_directory(target.branch_id,detached));
                parent=parent_list();
                retiring=find(parent,detached);
                if (!retiring||find(parent,target.branch_id)) { throw FileError::unsafe; }
            }
            if (retiring) {
                if (!retiring->directory||retiring->identity!=target.root) { throw FileError::unsafe; }
                verify(container_->sync_directory(""));
                const auto contents=container_->list(detached,directory_entries); verify(contents);
                if (!contents.entries.empty()) {
                    auto child=container_->open_root(detached,platform::FileRootMode::existing); verify(child);
                    if (!child.files) { throw FileError::unsupported; }
                    const auto root=child.files->root_identity(); verify(root);
                    const auto listing=child.files->list("",directory_entries); verify(listing);
                    const auto* lock=owner_lock(listing);
                    if (root.identity!=target.root||!lock||lock->identity!=target.owner_lock||
                        !std::ranges::is_permutation(contents.entries,listing.entries)) { throw FileError::unsafe; }
                    const auto paths=tree(*child.files,listing,target.root.device,op);
                    for (const auto& [path,directory]:paths) {
                        admitted(op);
                        if (directory) {
                            verify(child.files->sync_directory(path));
                            verify(child.files->remove_directory(path));
                        } else { verify(child.files->remove_file(path)); }
                    }
                    verify(child.files->sync_directory(""));
                    admitted(op);
                    verify(container_->remove_file(detached+"/owner.lock"));
                }
                parent=parent_list();
                const auto* final=find(parent,detached);
                if (!final||final->identity!=target.root||find(parent,target.branch_id)) { throw FileError::unsafe; }
                verify(container_->sync_directory(detached));
                admitted(op);
                verify(container_->remove_directory(detached));
            }
            verify(container_->sync_directory(""));
            const auto final=parent_list();
            if (find(final,target.branch_id)||find(final,detached)) { throw FileError::unsafe; }
            return {};
        } catch (FileError error) { return {error}; }
          catch (...) { return {FileError::io}; }
    }
    static constexpr std::size_t directory_entries=256, branch_entries=4096, depth_limit=8;
    static const platform::FileEntry* find(const platform::FileEntries& rows,std::string_view leaf) {
        const auto row=std::ranges::find(rows.entries,leaf,&platform::FileEntry::name);
        return row==rows.entries.end()?nullptr:&*row;
    }
    static const platform::FileEntry* owner_lock(const platform::FileEntries& rows) {
        const auto* row=find(rows,"owner.lock");
        return row&&!row->directory&&!row->bytes?row:nullptr;
    }
    static void verify(platform::FileResult result) {
        if (!result.ok()) { throw result.error; }
    }
    static void admitted(const storage::FileOperation& op) {
        if (op.stop.stop_requested()||std::chrono::steady_clock::now()>=op.deadline||
            (op.admitted&&!op.admitted(op.admission_context))||op.stop.stop_requested()||
            std::chrono::steady_clock::now()>=op.deadline) { throw FileError::cancelled; }
    }
    static std::vector<std::pair<std::string,bool>> tree(platform::DurableFiles& files,
            const platform::FileEntries& roots,std::uint64_t device,const storage::FileOperation& op) {
        std::vector<std::pair<std::string,bool>> paths;
        std::size_t visited{};
        std::set<std::uint64_t> seen;
        const auto add=[&](auto&& walk,const platform::FileEntries& entries,const std::string& parent,std::size_t depth)->void {
            if (depth>depth_limit) { throw FileError::limit; }
            for (const auto& row:entries.entries) {
                admitted(op);
                if (++visited>branch_entries) { throw FileError::limit; }
                if (row.identity.device!=device||!row.identity.inode||!seen.insert(row.identity.inode).second) { throw FileError::unsafe; }
                if (parent.empty()&&row.name=="owner.lock") { continue; }
                auto path=parent.empty()?row.name:parent+'/'+row.name;
                if (row.directory) {
                    const auto children=files.list(path,directory_entries); verify(children);
                    walk(walk,children,path,depth+1);
                }
                paths.emplace_back(std::move(path),row.directory);
            }
        };
        add(add,roots,{},0);
        return paths;
    }
    std::unique_ptr<platform::DurableFiles> container_;
    std::size_t limit_;
    Layout layout(std::string_view requested) {
        if (const auto checked=container_->check_root();!checked.ok()) {return {checked.error};}
        auto rows=container_->list("",limit_+1);if(!rows.ok()) {return {rows.error};}
        if (rows.entries.size()>limit_+1) {return {FileError::limit};}
        std::sort(rows.entries.begin(),rows.entries.end(),[](const auto& a,const auto& b){return a.name<b.name;});
        Layout result;bool lock=false;std::string_view previous;
        std::set<std::string_view> identities;
        for(const auto& row:rows.entries) {
            if(row.name==previous) {return {FileError::unsafe};}previous=row.name;
            if(row.name=="owner.lock" && !row.directory) {lock=true;continue;}
            auto id=std::string_view(row.name);
            if (id.ends_with(retiring_suffix)) { id.remove_suffix(retiring_suffix.size()); result.retiring=true; }
            if(!branch_id(id)||!row.directory||!identities.insert(id).second) {return {FileError::unsafe};}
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

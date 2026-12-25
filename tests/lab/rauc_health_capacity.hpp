#pragma once

#include "rauc_install_journal.hpp"
#include "rauc_health_plan_record.hpp"
#include <sbk_edge/platform/linux/durable_files.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sbk::edge::rauc_health_capacity {
namespace journal=rauc_install_journal;
namespace plans=rauc_health_plan_record;
namespace record=boot_effect_record;
namespace files=root_reader_source;
namespace publication=rauc_record_publication;
using boot_effect_lab::Fd;
using boot_effect_lab::need;
using Json=nlohmann::json;

// Physical storage only. Neither Bank nor Session can authorize a NOR effect.
class Bank final {
public:
    static constexpr std::size_t max_sessions=4;
    enum class Role:std::size_t { binding,intent,plan,receipt,outcome,good,count };
    static constexpr std::size_t role_count=static_cast<std::size_t>(Role::count);
    static constexpr std::size_t binding_capacity=16384,manifest_limit=65536;
    static std::string directory_name(std::uint32_t generation){need(generation>0,"health capacity generation name");return "health-capacity-"+std::to_string(generation);}
    class Session final:public publication::Publisher {
    public:
        const std::string& operation() const {return operation_;}
        std::size_t index() const {return index_;}
        bool logical_storage() const noexcept override {return static_cast<bool>(bank_.owner_.publication_owner_);}
        bool health_window_storage() const noexcept override {
            return logical_storage()&&bank_.owner_.publication_owner_->health_window_storage();
        }
        publication::Records logical_records() const override {
            if(!logical_storage()){return {};}
            return bank_.owner_.publication_owner_->logical_records();
        }
        std::optional<publication::CheckpointView> committed_checkpoint() const override {
            if(!logical_storage()){return {};}
            return bank_.owner_.publication_owner_->committed_checkpoint();
        }
        std::optional<publication::HealthCheckpointView> committed_health_checkpoint() const override {
            return logical_storage()?bank_.owner_.publication_owner_->committed_health_checkpoint():std::nullopt;
        }
        void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override {
            bank_.check();need(uid==bank_.owner_.uid_&&gid==bank_.owner_.gid_&&
                files::same(files::stat(directory),files::stat(bank_.owner_.directory_.get()))&&
                files::same(files::stat(lease),files::stat(bank_.owner_.lease_.get())),"health capacity foreign owner");
            need(bank_.read(bank_.directory_.get(),bank_.binding_name(index_))==binding_,"health capacity binding changed");
        }
        void check_completion_capacity() const override {
            check_owner(bank_.owner_.directory_.get(),bank_.owner_.lease_.get(),bank_.owner_.uid_,bank_.owner_.gid_);
            for(const auto role:{Role::receipt,Role::outcome,Role::good}){
                const auto& file=bank_.slots_[index_][position(role)];
                need(!bank_.absent(bank_.directory_.get(),file.source),"health completion resource consumed/missing");
                bank_.check_file(bank_.directory_.get(),file.source,file);
                need(files::stat(file.fd.get()).st_size==0&&extent(file),"health completion extent unavailable");
            }
        }
        bool publish(const std::string& target,const std::string& bytes,const publication::CanReplace& replace,const publication::Cut& cut) override {
            check_owner(bank_.owner_.directory_.get(),bank_.owner_.lease_.get(),bank_.owner_.uid_,bank_.owner_.gid_);
            const auto role=validate(target,bytes);return bank_.publish(index_,role,target,bytes,replace,cut,false);
        }
    private:
        friend class Bank;
        Session(Bank& bank,std::size_t index,std::string binding,std::string intent,std::string operation)
            :bank_(bank),index_(index),binding_(std::move(binding)),intent_(std::move(intent)),operation_(std::move(operation)){}
        Role validate(const std::string& target,const std::string& bytes) const {
            const auto prefix="healthy-"+operation_+'-';
            if(target==prefix+"intent.json"){need(bytes==intent_,"health capacity intent bytes changed");return Role::intent;}
            if(target=="health-plan-"+operation_+".json"){
                const auto plan=plans::decode(bytes);need(plan&&plan->expected.operation==operation_&&plan->expected.generation==bank_.generation(),"health capacity plan scope");return Role::plan;
            }
            if(target==prefix+"receipt.json"){
                need(bytes==plans::expected_receipt(intent_),"health capacity receipt scope");return Role::receipt;
            }
            if(target==prefix+"outcome.json"){
                const auto value=record::parse(bytes,record::Kind::no_effect);
                need(value&&record::same_no_effect(intent_,*value)&&value->at("version")==2,"health capacity outcome scope");return Role::outcome;
            }
            const auto value=rauc_last_good_record::decode(bytes);
            need(value&&value->operation==operation_&&value->generation==bank_.generation()&&
                target==journal::Leaf{value->generation,journal::Kind::last_good,value->revision}.name(),"health capacity last-good scope");
            return Role::good;
        }
        Bank& bank_;std::size_t index_;std::string binding_,intent_,operation_;
    };

    static std::unique_ptr<Bank> reserve(const journal::Journal& owner,int directory,int lease,std::size_t sessions,publication::Cut cut={}) {
        need(absent(directory,"preallocation.json")&&absent(directory,"preallocation.next"),"health capacity use preinstalled resource owner");
        const auto history=owner.snapshot();need(owner.disarm_==journal::DisarmPolicy::required&&history.latest&&history.latest->receipt&&
            !history.latest->receipt->recovered&&history.latest->receipt->outcome==rauc_install_record::Readback::installed&&!history.staging,
            "health capacity requires installed no-grant scope");
        if(history.latest_activation&&history.latest_activation->intent.generation==history.latest->intent.generation){
            need(history.latest_activation->intent.version==2&&!history.latest_activation->receipt,"health capacity must precede activation grant");
        }
        need(sessions>0&&sessions<=max_sessions&&history.entries+sessions*5+3<=journal::native_journal_entries,"health capacity slot/entry quota");
        if(!absent(directory,"manifest.json")){auto bank=reopen(owner,directory,lease);need(bank->slots_.size()==sessions&&bank->generation()==history.latest->intent.generation,"health capacity slot/install scope changed");return bank;}
        auto bank=std::unique_ptr<Bank>(new Bank(owner,directory,lease));bank->scope_=bank->scope(history.latest->intent.generation);bank->slots_.resize(sessions);
        bank->scan();const bool pending=!absent(directory,"manifest.next");
        for(std::size_t index=0;index<sessions;++index){for(std::size_t n=0;n<role_count;++n){
            auto& file=bank->slots_[index][n];file.source=source_name(index,static_cast<Role>(n));file.capacity=capacity(static_cast<Role>(n));
            file.fd=Fd(::openat(directory,file.source.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(pending?0:(O_CREAT|O_EXCL)),0600));
            const bool fresh=!pending&&file.fd.get()>=0;
            if(file.fd.get()<0){need(!pending&&errno==EEXIST,"health capacity missing source");file.fd=Fd(::openat(directory,file.source.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));}
            if(fresh){need(!::fchmod(file.fd.get(),0600),"health capacity file mode");}
            bank->owner_.check_owned_file(directory,file.source,file.fd.get(),file.capacity);need(files::stat(file.fd.get()).st_size==0,"health capacity nonempty uncommitted source");
            file.identity=files::stat(file.fd.get());point(cut,publication::Step::created);
            need(!::fallocate(file.fd.get(),FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(file.capacity)),"health capacity allocation");
            need(!::fsync(file.fd.get())&&extent(file),"health capacity file sync/extent");
        }}
        need(!::fsync(lease)&&!::fsync(bank->owner_.lease_.get())&&!::fsync(directory),"health capacity owner/directory sync");
        bank->manifest_=bank->manifest();point(cut,publication::Step::written);
        Fd output(::openat(directory,"manifest.next",O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(pending?0:(O_CREAT|O_EXCL)),0600));
        need(output.get()>=0,"health capacity manifest create");if(!pending){need(!::fchmod(output.get(),0600),"health capacity manifest mode");}
        bank->owner_.check_owned_file(directory,"manifest.next",output.get(),manifest_limit);
        need(bank->manifest_.starts_with(bank->read(directory,"manifest.next",manifest_limit)),"health capacity foreign manifest staging");
        bank->write(output.get(),bank->manifest_);need(!::ftruncate(output.get(),static_cast<off_t>(bank->manifest_.size()))&&!::fsync(output.get()),"health capacity manifest sync");
        need(!::close(output.release()),"health capacity manifest close");point(cut,publication::Step::file_synced);bank->check_leases();
        need(!::syscall(SYS_renameat2,directory,"manifest.next",directory,"manifest.json",RENAME_NOREPLACE),"health capacity manifest no-replace");
        point(cut,publication::Step::renamed);need(!::fsync(directory),"health capacity manifest parent sync");point(cut,publication::Step::directory_synced);
        bank->check();return bank;
    }

    // Storage only: called by the native installer after candidate validation,
    // before disarm. The later installed receipt is still independently required.
    static std::unique_ptr<Bank> preallocate_named(const journal::Journal& owner,int state,int directory,int lease,
        const rauc_install_record::Intent& request,std::size_t sessions) {
        const auto name=directory_name(request.generation);
        check_named_bank(state,name,directory,owner.uid_,owner.gid_);
        auto bank=preallocate(owner,directory,lease,request,sessions);
        bank->pin_state(state,name);
        bank->check_pending();
        return bank;
    }

    static std::unique_ptr<Bank> preallocate(const journal::Journal& owner,int directory,int lease,
        const rauc_install_record::Intent& request,std::size_t sessions,publication::Cut cut={}) {
        const auto history=owner.snapshot();
        (void)preinstall_request(request);
        need(owner.disarm_==journal::DisarmPolicy::required&&
            !history.staging&&(!history.latest||history.latest->receipt)&&
            request.generation==(history.latest?history.latest->intent.generation+1U:1U)&&
            (!history.latest_disarm||history.latest_disarm->intent.generation<request.generation)&&
            sessions>0&&sessions<=max_sessions&&history.entries+sessions*5+9<=journal::native_journal_entries,
            "health preallocation requires clean next generation/quota");
        if(!absent(directory,"preallocation.json")){
            auto bank=reopen_preallocated(owner,directory,lease);need(*bank->planned_==request&&bank->slots_.size()==sessions,"health preallocation request conflict");return bank;
        }
        auto bank=std::unique_ptr<Bank>(new Bank(owner,directory,lease));bank->planned_=request;bank->slots_.resize(sessions);bank->scan();
        bank->check_journal_capacity();
        need(absent(directory,"manifest.json"),"health preallocation already sealed");
        const bool pending=!absent(directory,"preallocation.next");
        for(std::size_t index=0;index<sessions;++index){for(std::size_t n=0;n<role_count;++n){
            auto& file=bank->slots_[index][n];file.source=source_name(index,static_cast<Role>(n));file.capacity=capacity(static_cast<Role>(n));
            bank->allocate_empty(file,pending,cut);
        }}
        bank->seal_.source="manifest.next";bank->seal_.capacity=manifest_limit;bank->allocate_empty(bank->seal_,pending,cut);
        need(!::fsync(lease)&&!::fsync(bank->owner_.lease_.get())&&!::fsync(directory),"health preallocation sync");
        bank->preallocation_=bank->preallocation_value().dump()+'\n';point(cut,publication::Step::written);
        Fd output(::openat(directory,"preallocation.next",O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(pending?0:(O_CREAT|O_EXCL)),0600));
        need(output.get()>=0,"health preallocation ledger create");if(!pending){need(!::fchmod(output.get(),0600),"health preallocation ledger mode");}
        bank->owner_.check_owned_file(directory,"preallocation.next",output.get(),manifest_limit);
        need(bank->preallocation_.starts_with(bank->read(directory,"preallocation.next",manifest_limit)),"health preallocation staging conflict");
        write(output.get(),bank->preallocation_);need(!::fsync(output.get())&&!::close(output.release()),"health preallocation ledger sync");
        point(cut,publication::Step::file_synced);bank->check_leases();
        need(!::syscall(SYS_renameat2,directory,"preallocation.next",directory,"preallocation.json",RENAME_NOREPLACE),"health preallocation ledger no-replace");
        point(cut,publication::Step::renamed);need(!::fsync(directory),"health preallocation ledger parent sync");point(cut,publication::Step::directory_synced);
        bank->check_preallocated();return bank;
    }

    static std::unique_ptr<Bank> reopen_preallocated(const journal::Journal& owner,int directory,int lease) {
        auto bank=std::unique_ptr<Bank>(new Bank(owner,directory,lease));
        need(absent(directory,"preallocation.next")&&absent(directory,"manifest.json"),"health preallocation incomplete/already sealed");
        bank->preallocation_=bank->read(directory,"preallocation.json",manifest_limit);const auto value=parse(bank->preallocation_,manifest_limit);
        bank->planned_=read_preinstall_request(value.at("request").get<std::string>());
        const auto& rows=value.at("files");need(rows.is_array()&&!rows.empty()&&rows.size()<=max_sessions,"health preallocation rows");bank->slots_.resize(rows.size());
        for(std::size_t index=0;index<rows.size();++index){need(rows[index].is_array()&&rows[index].size()==role_count,"health preallocation role count");
            for(std::size_t n=0;n<role_count;++n){auto& file=bank->slots_[index][n];file.source=source_name(index,static_cast<Role>(n));file.capacity=capacity(static_cast<Role>(n));
                bank->open_empty(file);need(node(file.identity)==rows[index][n],"health preallocation source replaced");}}
        bank->seal_.source="manifest.next";bank->seal_.capacity=manifest_limit;bank->open_existing(bank->seal_);
        need(node(bank->seal_.identity)==value.at("manifest_file"),"health preallocation manifest inode replaced");
        bank->check_preallocated();return bank;
    }

    // No O_CREAT/fallocate here. The exact manifest inode was allocated before
    // install, and the five later health roles remain untouched until binding.
    void seal_installed(publication::Cut cut={}) {
        check_preallocated();const auto history=owner_.snapshot();
        need(history.latest&&history.latest->intent.generation==planned_->generation&&!history.staging&&
            (!history.latest_activation||history.latest_activation->intent.generation<planned_->generation)&&
            history.latest_disarm&&history.latest_disarm->intent.generation==planned_->generation&&
            history.latest_disarm->intent.before==planned_->nor_before,"health preallocation install/disarm scope");
        auto expected=*planned_;expected.nor_before=history.latest->intent.nor_before;
        need(expected==history.latest->intent,"health preallocation installed request changed");
        scope_=scope(planned_->generation);manifest_=manifest();const auto old=read(directory_.get(),"manifest.next",manifest_limit);
        need(manifest_.starts_with(old),"health preallocation seal conflict");point(cut,publication::Step::created);
        if(old!=manifest_){need(extent(seal_),"health preallocation manifest extent lost");write(seal_.fd.get(),manifest_);}
        point(cut,publication::Step::written);need(!::fsync(seal_.fd.get()),"health preallocation sealed file sync");point(cut,publication::Step::file_synced);
        check_preallocated();check_file(directory_.get(),"manifest.next",seal_);need(read(directory_.get(),"manifest.next",manifest_limit)==manifest_,"health preallocation sealed bytes changed");
        need(!::syscall(SYS_renameat2,directory_.get(),"manifest.next",directory_.get(),"manifest.json",RENAME_NOREPLACE),"health preallocation sealed no-replace");
        point(cut,publication::Step::renamed);need(!::fsync(directory_.get()),"health preallocation sealed parent sync");point(cut,publication::Step::directory_synced);check();
    }

    void check_pending() const {
        check_preallocated();
        need(files::stat(seal_.fd.get()).st_size==0&&extent(seal_),"health preallocation pending manifest extent");
    }

    static std::unique_ptr<Bank> reopen(const journal::Journal& owner,int directory,int lease) {
        auto bank=std::unique_ptr<Bank>(new Bank(owner,directory,lease));
        need(absent(directory,"manifest.next"),"health capacity incomplete manifest");bank->manifest_=bank->read(directory,"manifest.json",manifest_limit);
        const auto value=parse(bank->manifest_,manifest_limit);const auto version=record::integer(value.at("version"),2);
        need(value.at("format")=="sbk.edge.qemu.health-capacity"&&(version==1||version==2),"health capacity manifest format");
        if(version==2){bank->preallocation_=bank->read(directory,"preallocation.json",manifest_limit);
            const auto early=parse(bank->preallocation_,manifest_limit);bank->planned_=read_preinstall_request(early.at("request").get<std::string>());
            bank->seal_.source="manifest.json";bank->seal_.capacity=manifest_limit;
            bank->open_existing(bank->seal_);need(node(bank->seal_.identity)==early.at("manifest_file"),"health capacity manifest inode replaced");}
        const auto generation=record::integer(value.at("scope").at("generation"),UINT32_MAX);need(generation>0,"health capacity generation");
        bank->scope_=bank->scope(static_cast<std::uint32_t>(generation));need(value.at("scope")==bank->scope_,"health capacity installed scope changed");
        const auto& rows=value.at("files");need(rows.is_array()&&!rows.empty()&&rows.size()<=max_sessions,"health capacity manifest slots");bank->slots_.resize(rows.size());bank->scan();
        std::set<std::string> operations;
        for(std::size_t index=0;index<rows.size();++index){need(rows[index].is_array()&&rows[index].size()==role_count,"health capacity role count");
            std::string operation;
            for(std::size_t n=0;n<role_count;++n){const auto role=static_cast<Role>(n);auto& file=bank->slots_[index][n];file.source=source_name(index,role);file.capacity=capacity(role);
                auto location=bank->location(index,role,operation);file.fd=Fd(::openat(location.directory,location.name.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
                bank->owner_.check_owned_file(location.directory,location.name,file.fd.get(),file.capacity);file.identity=files::stat(file.fd.get());
                need(node(file.identity)==rows[index][n],"health capacity original inode changed");
                if(role==Role::binding&&!absent(directory,binding_name(index))){const auto binding=bank->decode_binding(index,bank->read(directory,binding_name(index),binding_capacity));operation=binding.at("operation").get<std::string>();need(operations.insert(operation).second,"health capacity duplicate operation");}
                if(files::stat(file.fd.get()).st_size==0){need(extent(file),"health capacity pending extent missing");}
            }
        }
        need(bank->manifest()==bank->manifest_,"health capacity canonical manifest changed");bank->check();return bank;
    }

    // Native foreground only opens provisioned names. In particular, a missing
    // owner.lock must never be silently recreated after reboot.
    static std::unique_ptr<Bank> open_preinstalled(const journal::Journal& owner,int state,std::uint32_t generation){
        const auto parent=files::stat(state);need(S_ISDIR(parent.st_mode)&&parent.st_uid==owner.uid_&&parent.st_gid==owner.gid_&&
            !(parent.st_mode&0022),"health capacity protected state root");
        const auto name=directory_name(generation);Fd directory(::openat(state,name.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
        need(directory.get()>=0,"health capacity preinstalled directory missing");
        Fd lease(::openat(directory.get(),"owner.lock",O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
        need(lease.get()>=0,"health capacity preinstalled lock missing");auto bank=reopen(owner,directory.get(),lease.get());
        need(!bank->preallocation_.empty()&&bank->generation()==generation,"health capacity preinstalled scope required");
        bank->pin_state(state,name);
        bank->revalidate_resources();return bank;
    }

    void revalidate_resources() const {
        check();for(std::size_t index=0;index<slots_.size();++index){std::string operation;
            if(!absent(directory_.get(),binding_name(index))){operation=decode_binding(index,read(directory_.get(),binding_name(index),binding_capacity)).at("operation").get<std::string>();}
            for(std::size_t n=0;n<role_count;++n){const auto& file=slots_[index][n];const auto place=location(index,static_cast<Role>(n),operation);
                check_file(place.directory,place.name,file);const auto current=files::stat(file.fd.get());
                if(current.st_size==0){need(extent(file),"health capacity unused resource extent missing");}}
        }
    }

    std::unique_ptr<Session> bind(const Json& intent,publication::Cut cut={}) {
        require_writer();
        check();const auto history=owner_.snapshot();need(history.latest&&history.latest->intent.generation==generation()&&history.latest_activation&&
            history.latest_activation->intent.generation==generation()&&history.latest_activation->receipt&&history.latest_activation->receipt->outcome==rauc_activation_record::Readback::activated,
            "health capacity binding requires activated current install");
        const auto raw=intent.dump()+'\n',operation=intent.at("operation").get<std::string>();
        need(raw.size()<=rauc_install_record::max_record_bytes&&record::parse(raw,record::Kind::intent)&&intent.at("version")==5&&record::hex(operation,32),"health capacity intent binding");
        for(std::size_t index=0;index<slots_.size();++index){if(!absent(directory_.get(),binding_name(index))){
            const auto bytes=read(directory_.get(),binding_name(index),binding_capacity);const auto binding=decode_binding(index,bytes);
            if(binding.at("operation")==operation){need(binding.at("intent")==raw,"health capacity operation intent conflict");return session(index,bytes);}
        }}
        const auto prefix="healthy-"+operation+'-';
        for(const auto& target:{prefix+"intent.json",prefix+"intent.next",prefix+"receipt.json",prefix+"receipt.next",prefix+"outcome.json",prefix+"outcome.next","health-plan-"+operation+".json","health-plan-"+operation+".next"}){
            need(absent(owner_.directory_.get(),target),"health capacity operation already in journal");
        }
        for(std::size_t index=0;index<slots_.size();++index){if(!absent(directory_.get(),binding_name(index))){continue;}
            const auto bytes=binding(index,operation,raw),old=read(directory_.get(),source_name(index,Role::binding),binding_capacity);
            if(!bytes.starts_with(old)){continue;}
            for(std::size_t n=1;n<role_count;++n){const auto& file=slots_[index][n];check_file(directory_.get(),file.source,file);need(files::stat(file.fd.get()).st_size==0&&extent(file),"health capacity unbound role used");}
            (void)publish(index,Role::binding,binding_name(index),bytes,[&](std::string_view partial){return bytes.starts_with(partial);},cut,true);
            return session(index,bytes);
        }
        need(false,"health capacity session quota or pending binding");return {};
    }
    std::unique_ptr<Session> find(std::string_view operation) {
        require_writer();
        check();need(record::hex(operation,32),"health capacity operation");std::unique_ptr<Session> found;
        for(std::size_t index=0;index<slots_.size();++index){if(!absent(directory_.get(),binding_name(index))){const auto bytes=read(directory_.get(),binding_name(index),binding_capacity);
            const auto value=decode_binding(index,bytes);if(value.at("operation")==operation){need(!found,"health capacity duplicate binding");found=session(index,bytes);}
        }}need(found!=nullptr,"health capacity binding missing");return found;
    }
    std::size_t sessions() const {return slots_.size();}
    std::string preallocation_sha256() const {need(!preallocation_.empty(),"health capacity preallocation digest absent");return record::sha(preallocation_);}
    std::uint32_t generation() const {return scope_.at("generation").get<std::uint32_t>();}
    std::uint64_t inode(std::size_t index,Role role) const {return static_cast<std::uint64_t>(slots_.at(index).at(position(role)).identity.st_ino);}

private:
    struct File {Fd fd;struct stat identity{};std::string source;std::size_t capacity{};};
    struct Location {int directory;std::string name;};
    static std::shared_ptr<publication::Publisher> retain_journal_view(const journal::Journal& owner){
        if(!owner.publication_||!owner.publication_->logical_storage()){return {};}
        need(!owner.publication_->fixed_health_storage(),"fixed health journal owns its health slots");
        need(owner.publication_owner_&&owner.publication_owner_.get()==owner.publication_,"health capacity requires an owned mapped journal");
        return owner.publication_owner_;
    }
    void require_writer() const {
        need(!owner_.publication_owner_||owner_.publication_owner_->supports_health_placement(),
            "health capacity mapped journal needs a composed writer");
    }
    Bank(const journal::Journal& owner,int directory,int lease)
        :owner_(owner.directory_.get(),owner.lease_.get(),owner.disarm_,owner.uid_,owner.gid_,{},owner.fallback_,retain_journal_view(owner)),
         directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)) {
        check_leases();const auto bank=files::stat(directory_.get()),global=files::stat(owner_.directory_.get());
        need(bank.st_dev==global.st_dev&&bank.st_ino!=global.st_ino,"health capacity distinct same-filesystem directory");
        if(owner_.publication_owner_){
            need(files::same_mount(directory_.get(),owner_.directory_.get()),"mapped health capacity requires same mount");
        }
    }
    static std::size_t position(Role role){return static_cast<std::size_t>(role);}
    static std::size_t capacity(Role role){return role==Role::binding?binding_capacity:rauc_install_record::max_record_bytes;}
    static const char* label(Role role){constexpr std::array names{"binding","intent","plan","receipt","outcome","good"};return names.at(position(role));}
    static std::string source_name(std::size_t index,Role role){return "s"+std::to_string(index)+'-'+label(role)+".reserve";}
    static std::string binding_name(std::size_t index){return "s"+std::to_string(index)+"-binding.json";}
    static bool absent(int directory,const std::string& name){return journal::Journal::dispatch_absent(directory,name);}
    static Json node(const struct stat& value){return Json::array({static_cast<std::uint64_t>(value.st_dev),static_cast<std::uint64_t>(value.st_ino)});}
    static bool extent(const File& file){return platform::linux::LinuxFileIo{}.verify_allocation(file.fd.get(),file.capacity).ok();}
    static void point(const publication::Cut& cut,publication::Step step){if(cut){cut(step);}}
    static void write(int descriptor,std::string_view bytes){need(::lseek(descriptor,0,SEEK_SET)==0,"health capacity seek");journal::Journal::dispatch_write(descriptor,bytes);}
    static std::string preinstall_request(rauc_install_record::Intent request){
        const auto before=request.nor_before;need(rauc_disarm_record::valid_observation(before)&&before.source_attempts>0,"health preallocation initial NOR stamp");
        // The template validates non-NOR install fields. Its stamp is NOT an
        // installed intent or a post-disarm proof; the actual before is separate.
        request.nor_before.target_attempts=0;
        return Json{{"format","sbk.edge.qemu.health-preinstall-request"},{"version",1},
            {"install_template",rauc_install_record::encode_intent(request)},{"before_disarm",rauc_install_record::nor_json(before)}}.dump()+'\n';
    }
    static rauc_install_record::Intent read_preinstall_request(std::string_view raw){
        const auto value=parse(raw,manifest_limit);auto intent=rauc_install_record::decode_intent(value.at("install_template").get<std::string>());
        need(intent.has_value(),"health preallocation template");intent->nor_before=rauc_install_record::read_nor(value.at("before_disarm"));
        need(preinstall_request(*intent)==raw,"health preallocation canonical request");return *intent;
    }
    void open_existing(File& file){file.fd=Fd(::openat(directory_.get(),file.source.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));
        owner_.check_owned_file(directory_.get(),file.source,file.fd.get(),file.capacity);file.identity=files::stat(file.fd.get());}
    void open_empty(File& file){open_existing(file);need(file.identity.st_size==0&&extent(file),"health preallocation empty extent missing");}
    void allocate_empty(File& file,bool pending,const publication::Cut& cut){
        file.fd=Fd(::openat(directory_.get(),file.source.c_str(),O_RDWR|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC|(pending?0:(O_CREAT|O_EXCL)),0600));
        const bool fresh=!pending&&file.fd.get()>=0;
        if(file.fd.get()<0){need(!pending&&errno==EEXIST,"health preallocation source missing");open_existing(file);}
        if(fresh){need(!::fchmod(file.fd.get(),0600),"health preallocation source mode");}
        owner_.check_owned_file(directory_.get(),file.source,file.fd.get(),file.capacity);file.identity=files::stat(file.fd.get());
        need(file.identity.st_size==0,"health preallocation source used");point(cut,publication::Step::created);
        need(!::fallocate(file.fd.get(),FALLOC_FL_KEEP_SIZE,0,static_cast<off_t>(file.capacity))&&!::fsync(file.fd.get())&&extent(file),"health preallocation extent sync");
    }
    Json preallocation_value() const {
        need(planned_.has_value(),"health preallocation absent");auto value=manifest_value();value.erase("scope");value.erase("preallocation_sha256");
        value["format"]="sbk.edge.qemu.health-preallocation";value["version"]=1;value["request"]=preinstall_request(*planned_);
        value["manifest_file"]=node(seal_.identity);return value;
    }
    void check_preallocated() const {
        check_leases();scan();need(planned_&&absent(directory_.get(),"manifest.json")&&absent(directory_.get(),"preallocation.next")&&
            preallocation_value().dump()+'\n'==preallocation_&&read(directory_.get(),"preallocation.json",manifest_limit)==preallocation_,"health preallocation ledger changed");
        check_file(directory_.get(),"manifest.next",seal_);
        for(std::size_t index=0;index<slots_.size();++index){need(absent(directory_.get(),binding_name(index)),"health preallocation already bound");}
        for(const auto& row:slots_){for(const auto& file:row){check_file(directory_.get(),file.source,file);
            need(files::stat(file.fd.get()).st_size==0&&extent(file),"health preallocation source consumed/extent lost");}}
        check_journal_capacity();
    }
    void check_journal_capacity() const {
        if(owner_.publication_owner_){
            // The binding stays in the bank. Receipt and no-effect outcome are exclusive.
            constexpr std::size_t journal_records_per_session=4;
            owner_.publication_owner_->check_install_capacity(*planned_,owner_.fallback_,slots_.size()*journal_records_per_session);
        }
    }
    static Json parse(std::string_view bytes,std::size_t limit){
        need(!bytes.empty()&&bytes.size()<=limit,"health capacity JSON bound");std::vector<std::set<std::string>> keys;unsigned events{};
        return Json::parse(bytes,[&](int depth,Json::parse_event_t event,Json& value){need(depth<=12&&++events<=4096,"health capacity JSON complexity");
            if(event==Json::parse_event_t::object_start){keys.emplace_back();}else if(event==Json::parse_event_t::key){need(!keys.empty()&&keys.back().insert(value.get<std::string>()).second,"health capacity duplicate key");}
            else if(event==Json::parse_event_t::object_end){keys.pop_back();}
            return true;
        });
    }
    std::string read(int directory,const std::string& name,std::size_t limit=rauc_install_record::max_record_bytes) const {
        Fd file(::openat(directory,name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));owner_.check_owned_file(directory,name,file.get(),limit);
        const auto before=files::stat(file.get());std::string bytes(static_cast<std::size_t>(before.st_size),'\0');std::size_t offset=0;unsigned interrupted=0;
        while(offset<bytes.size()){const auto size=::pread(file.get(),bytes.data()+offset,bytes.size()-offset,static_cast<off_t>(offset));
            if(size<0&&errno==EINTR&&++interrupted<32){continue;}need(size>0&&static_cast<std::size_t>(size)<=bytes.size()-offset,"health capacity read");offset+=static_cast<std::size_t>(size);interrupted=0;}
        need(files::same(before,files::stat(file.get())),"health capacity content changed");owner_.check_owned_file(directory,name,file.get(),limit);
        need(!::close(file.release()),"health capacity checked close");return bytes;
    }
    static void check_named_bank(int state,const std::string& name,int directory,unsigned uid,unsigned gid){
        const auto parent=files::stat(state);struct stat named{};
        need(S_ISDIR(parent.st_mode)&&parent.st_uid==uid&&parent.st_gid==gid&&!(parent.st_mode&0022)&&
            !::fstatat(state,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&files::same(named,files::stat(directory)),
            "health capacity named state bank changed");
    }
    void pin_state(int state,const std::string& name){
        state_=Fd(::fcntl(state,F_DUPFD_CLOEXEC,3));need(state_.get()>=0,"health capacity state duplicate");state_name_=name;
        check_named_bank(state_.get(),state_name_,directory_.get(),owner_.uid_,owner_.gid_);
    }
    void check_leases() const {owner_.check_lease();owner_.check_directory_lease(directory_.get(),lease_.get(),owner_.uid_,owner_.gid_);
        if(state_.get()>=0){check_named_bank(state_.get(),state_name_,directory_.get(),owner_.uid_,owner_.gid_);}}
    Json scope(std::uint32_t generation) const {
        const auto installed=owner_.read(journal::Leaf{generation,journal::Kind::intent}.name()),receipt=owner_.read(journal::Leaf{generation,journal::Kind::receipt}.name());
        const auto value=rauc_install_record::decode_intent(installed);const auto done=rauc_install_record::decode_receipt(receipt);
        need(value&&done&&rauc_install_record::matches(installed,*done)&&!done->recovered&&done->outcome==rauc_install_record::Readback::installed,"health capacity actual installed records");
        return {{"generation",generation},{"job",value->job},{"release_sha256",value->release_sha256},{"install_intent_sha256",record::sha(installed)},{"install_receipt_sha256",record::sha(receipt)}};
    }
    Json manifest_value() const {
        Json rows=Json::array();for(const auto& slot:slots_){Json row=Json::array();for(const auto& file:slot){row.push_back(node(file.identity));}rows.push_back(std::move(row));}
        Json value{{"format","sbk.edge.qemu.health-capacity"},{"version",preallocation_.empty()?1:2},{"scope",scope_},{"directory",node(files::stat(directory_.get()))},{"lease",node(files::stat(lease_.get()))},
            {"journal",node(files::stat(owner_.directory_.get()))},{"journal_lease",node(files::stat(owner_.lease_.get()))},{"files",std::move(rows)}};
        if(!preallocation_.empty()){value["preallocation_sha256"]=record::sha(preallocation_);}return value;
    }
    std::string manifest() const {const auto bytes=manifest_value().dump()+'\n';need(bytes.size()<=manifest_limit,"health capacity manifest bound");return bytes;}
    void check() const {check_leases();scan();need(absent(directory_.get(),"manifest.next")&&absent(directory_.get(),"preallocation.next")&&
            scope(generation())==scope_&&read(directory_.get(),"manifest.json",manifest_limit)==manifest_,"health capacity manifest/scope changed");
        if(!preallocation_.empty()){need(preallocation_value().dump()+'\n'==preallocation_&&read(directory_.get(),"preallocation.json",manifest_limit)==preallocation_,"health capacity preallocation changed");
            check_file(directory_.get(),"manifest.json",seal_);const auto installed=rauc_install_record::decode_intent(owner_.read(journal::Leaf{generation(),journal::Kind::intent}.name()));
            need(installed&&planned_,"health capacity installed preallocation missing");auto expected=*planned_;expected.nor_before=installed->nor_before;
            need(expected==*installed,"health capacity installed preallocation scope");}}
    std::string binding(std::size_t index,const std::string& operation,const std::string& raw) const {
        const auto bytes=Json{{"format","sbk.edge.qemu.health-capacity-binding"},{"version",1},{"manifest_sha256",record::sha(manifest_)},{"index",index},{"operation",operation},{"intent",raw}}.dump()+'\n';
        need(bytes.size()<=binding_capacity,"health capacity binding bound");return bytes;
    }
    Json decode_binding(std::size_t index,std::string_view bytes) const {
        const auto value=parse(bytes,binding_capacity);const auto raw=value.at("intent").get<std::string>(),operation=value.at("operation").get<std::string>();
        const auto intent=record::parse(raw,record::Kind::intent);
        need(raw.size()<=rauc_install_record::max_record_bytes&&intent&&intent->at("version")==5&&intent->at("operation")==operation&&raw==intent->dump()+'\n'&&
            binding(index,operation,raw)==bytes,"health capacity binding scope/bytes");return value;
    }
    std::unique_ptr<Session> session(std::size_t index,const std::string& bytes){const auto value=decode_binding(index,bytes);return std::unique_ptr<Session>(new Session(*this,index,bytes,value.at("intent").get<std::string>(),value.at("operation").get<std::string>()));}
    std::string target(std::size_t index,Role role,const std::string& operation) const {
        if(role==Role::binding){return binding_name(index);}need(record::hex(operation,32),"health capacity unbound published role");
        if(role==Role::plan){return "health-plan-"+operation+".json";}
        if(role==Role::good){const auto& plan=slots_[index][position(Role::plan)];const auto location=this->location(index,Role::plan,operation);
            check_file(location.directory,location.name,plan);const auto value=plans::decode(read(location.directory,location.name));
            need(value&&value->expected.operation==operation&&value->expected.generation==generation(),"health capacity last-good plan unavailable");
            return journal::Leaf{generation(),journal::Kind::last_good,value->expected.revision}.name();}
        return "healthy-"+operation+'-'+label(role)+".json";
    }
    Location location(std::size_t index,Role role,const std::string& operation) const {
        const auto source=source_name(index,role);const bool original=!absent(directory_.get(),source);
        if(role!=Role::binding&&operation.empty()){need(original,"health capacity unpublished source missing");return {directory_.get(),source};}
        if(role==Role::good&&original){
            const auto plan_location=this->location(index,Role::plan,operation);
            if(!plans::decode(read(plan_location.directory,plan_location.name))){return {directory_.get(),source};}
        }
        const auto final=target(index,role,operation);const int destination=role==Role::binding?directory_.get():owner_.directory_.get();
        const auto stage=final.substr(0,final.size()-5)+".next";
        const bool completed=!absent(destination,final),staged=role!=Role::binding&&!absent(destination,stage);
        need(!staged||!owner_.publication_owner_,"mapped health capacity cannot adopt a named stage");
        need(static_cast<unsigned>(original)+static_cast<unsigned>(completed)+static_cast<unsigned>(staged)==1,"health capacity missing/duplicate role");
        return original?Location{directory_.get(),source}:Location{destination,completed?final:stage};
    }
    void check_file(int directory,const std::string& name,const File& file) const {
        owner_.check_owned_file(directory,name,file.fd.get(),file.capacity);
        need(node(files::stat(file.fd.get()))==node(file.identity),"health capacity original descriptor changed");
    }
    bool publish(std::size_t index,Role role,const std::string& final,const std::string& bytes,const publication::CanReplace& replace,const publication::Cut& cut,bool local) {
        check();need(!bytes.empty()&&bytes.size()<=capacity(role),"health capacity record bound");auto& file=slots_[index][position(role)];
        const int destination=local?directory_.get():owner_.directory_.get();const auto stage=final.substr(0,final.size()-5)+".next";
        const bool source=!absent(directory_.get(),file.source),completed=!absent(destination,final),staged=!local&&!absent(destination,stage);
        const bool mapped=!local&&static_cast<bool>(owner_.publication_owner_);
        need(!staged||!mapped,"mapped health capacity cannot adopt a named stage");
        need(static_cast<unsigned>(source)+static_cast<unsigned>(completed)+static_cast<unsigned>(staged)==1,"health capacity publication namespace");
        auto location=source?Location{directory_.get(),file.source}:Location{destination,completed?final:stage};check_file(location.directory,location.name,file);
        const auto old=read(location.directory,location.name,file.capacity);
        if(completed){need(old==bytes,"health capacity committed bytes conflict");
            need(!::fsync(file.fd.get())&&!::fsync(destination)&&(!mapped||!::fsync(directory_.get())),"health capacity committed sync");return false;}
        need(old==bytes||replace(old),"health capacity partial payload conflict");point(cut,publication::Step::created);
        if(old!=bytes){need(extent(file),"health capacity remaining extent missing");write(file.fd.get(),bytes);
            if(files::stat(file.fd.get()).st_size>static_cast<off_t>(bytes.size())){need(!::ftruncate(file.fd.get(),static_cast<off_t>(bytes.size())),"health capacity final size");}}
        point(cut,publication::Step::written);need(!::fsync(file.fd.get()),"health capacity payload sync");point(cut,publication::Step::file_synced);check_leases();
        check_file(location.directory,location.name,file);need(read(location.directory,location.name,file.capacity)==bytes,"health capacity payload changed");
        if(mapped){
            owner_.publication_owner_->place_health_record({directory_.get(),lease_.get(),file.fd.get(),file.source,final,bytes,generation()},cut);
            check();
            check_file(destination,final,file);need(read(destination,final,file.capacity)==bytes,"health capacity published readback");return true;
        }
        if(source&&!local){need(!::syscall(SYS_renameat2,directory_.get(),file.source.c_str(),destination,stage.c_str(),RENAME_NOREPLACE),"health capacity inode move");
            need(!::fsync(destination)&&!::fsync(directory_.get()),"health capacity source/destination sync");location={destination,stage};}
        check_file(location.directory,location.name,file);
        need(!::syscall(SYS_renameat2,location.directory,location.name.c_str(),destination,final.c_str(),RENAME_NOREPLACE),"health capacity final no-replace");
        point(cut,publication::Step::renamed);need(!::fsync(destination),"health capacity final directory sync");point(cut,publication::Step::directory_synced);
        check_file(destination,final,file);need(read(destination,final,file.capacity)==bytes,"health capacity published readback");return true;
    }
    void scan() const {
        std::set<std::string> allowed{"owner.lock","manifest.json","manifest.next"};for(std::size_t index=0;index<slots_.size();++index){allowed.insert(binding_name(index));for(std::size_t n=0;n<role_count;++n){allowed.insert(source_name(index,static_cast<Role>(n)));}}
        if(planned_){allowed.insert("preallocation.json");allowed.insert("preallocation.next");}
        const int descriptor=::openat(directory_.get(),".",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);need(descriptor>=0,"health capacity directory scan");
        struct Close{void operator()(DIR* value)const{(void)::closedir(value);}};std::unique_ptr<DIR,Close> stream(::fdopendir(descriptor));if(!stream){(void)::close(descriptor);need(false,"health capacity directory stream");}
        std::size_t count=0;for(;;){errno=0;const auto* entry=::readdir(stream.get());if(!entry){need(errno==0,"health capacity readdir");break;}
            const std::string name(entry->d_name);if(name=="."||name==".."){continue;}need(++count<=allowed.size()&&allowed.contains(name),"health capacity unknown resource name");
            Fd file(::openat(directory_.get(),name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC));owner_.check_owned_file(directory_.get(),name,file.get(),manifest_limit);
        }
    }
    journal::Journal owner_;Fd directory_,lease_;Json scope_;std::string manifest_,preallocation_;std::vector<std::array<File,role_count>> slots_;
    std::optional<rauc_install_record::Intent> planned_;File seal_;
    Fd state_;std::string state_name_;
};
} // namespace sbk::edge::rauc_health_capacity

#pragma once

#include "rauc_lineage_checkpoint.hpp"

#include "rauc_reader_inventory.hpp"
#include "rauc_atomic_file.hpp"
#include "rauc_fixed_health_slots.hpp"
#include "rauc_health_window.hpp"
#include <sbk_edge/update/root_job_records.hpp>
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sbk::edge::rauc_journal_slots {
namespace publication=rauc_record_publication;
namespace inventory=root_reader_inventory;
namespace record=boot_effect_record;
namespace install=rauc_install_record;
namespace health=rauc_fixed_health_slots;
using boot_effect_lab::Fd;
using boot_effect_lab::need;

class Retained final : public publication::Publisher {
public:
    using HealthRoots=std::map<std::string,std::filesystem::path>;
    enum class Capture { current_history, retirement_history };
    struct RetirementHistory {
        publication::Records records;
        std::map<std::uint32_t,std::shared_ptr<const rauc_health_window::RetainedHead>> rolling;
    };
    static std::shared_ptr<Retained> open(update::RootJobRecordStore&,std::string_view current,int directory,int lease,
        publication::Work={},unsigned uid=0,unsigned gid=0,std::shared_ptr<const rauc_lineage_checkpoint::Reader> checkpoint={},
        const HealthRoots& health_roots={},Capture capture=Capture::current_history);
    bool logical_storage() const noexcept override{return true;}
    publication::Records logical_records() const override{
        check_owner(directory_.get(),lease_.get(),uid_,gid_);return records_;
    }
    std::optional<publication::CheckpointView> committed_checkpoint() const override {
        if(!checkpoint_){return {};}
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        return checkpoint_->checked_view();
    }
    std::optional<publication::HealthCheckpointView> committed_health_checkpoint() const override {
        if(!health_){return {};}
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        return publication::HealthCheckpointView{health_->frontier(boot_effect_lab::window(clock_)).boundary()};
    }
    const std::optional<RetirementHistory>& retirement_history(const update::UpdateWindow& operation) const {
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        if(retirement_history_){
            for(const auto& [generation,head]:retirement_history_->rolling){
                need(head->frontier(operation).payload().generation==generation,"retirement health generation changed");
            }
        }
        return retirement_history_;
    }
    void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override{
        namespace source=root_reader_source;
        const auto root=source::stat(directory),lock=source::stat(lease);struct stat named{};
        need(uid==uid_&&gid==gid_&&source::same(root,root_)&&source::same(lock,lock_)&&
             !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&source::same(lock,named)&&
             !::flock(lease,LOCK_EX|LOCK_NB),"retained journal owner changed");
    }
    void check_completion_capacity() const override{throw std::runtime_error("retained journal is read-only");}
    bool publish(const std::string&,const std::string&,const publication::CanReplace&,const publication::Cut&) override{
        throw std::runtime_error("retained journal is read-only");
    }
private:
    friend class sbk::edge::rauc_journal_slots::Publisher;
    Retained(int directory,int lease,unsigned uid,unsigned gid,publication::Records records,
             std::shared_ptr<const rauc_lineage_checkpoint::Reader> checkpoint={},
             std::shared_ptr<const rauc_health_window::RetainedHead> health={})
        :directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),
         root_(root_reader_source::stat(directory_.get())),lock_(root_reader_source::stat(lease_.get())),uid_(uid),gid_(gid),
         records_(std::move(records)),checkpoint_(std::move(checkpoint)),health_(std::move(health)) {
        need(S_ISDIR(root_.st_mode)&&root_.st_uid==uid&&root_.st_gid==gid&&(root_.st_mode&07777)==0700&&
             S_ISREG(lock_.st_mode)&&lock_.st_uid==uid&&lock_.st_gid==gid&&(lock_.st_mode&07777)==0600&&
             lock_.st_size==0&&lock_.st_nlink==1,"retained journal protected owner");
        check_owner(directory,lease,uid,gid);
    }
    Fd directory_,lease_;
    const struct stat root_,lock_;
    const unsigned uid_,gid_;
    const publication::Records records_;
    const std::shared_ptr<const rauc_lineage_checkpoint::Reader> checkpoint_;
    const std::shared_ptr<const rauc_health_window::RetainedHead> health_;
    std::optional<RetirementHistory> retirement_history_;
    mutable boot_effect_lab::Clock clock_;
};

// Native LAB journal I/O adapter with one writable session and immutable
// predecessor records observed under the same global owner lock.
class Publisher final:public publication::Publisher {
    struct Anchor {Publisher* owner;};
    class DispatchSlot;
    struct ActivationInputs {
        update::RootJobRecordSnapshot reserved;
        std::shared_ptr<const update::RootJobRecordCapturePin> reserved_pin;
        publication::Records physical;
        inventory::FileIdentities identities;
        std::optional<publication::CheckpointView> lineage;
        std::optional<publication::HealthCheckpointView> health;
    };
public:
    enum class Profile { immutable_records,dispatch_v2,fixed_health };
    static constexpr std::size_t maximum_records=126,maximum_name=128;
    static constexpr std::size_t payload_capacity=2+maximum_name+install::max_record_bytes;
    static constexpr std::size_t completion_records=6;
    static void check_fresh_fixed_health_capacity(std::size_t names,std::size_t generic_count){
        constexpr auto missing_records=install_records.size()+1U; // Includes the dedicated activation terminal.
        check_fallback_quota(names,missing_records,health::maximum_boots*5U);
        need(generic_count>=missing_records-1U+fallback_margin,"mapped install and fallback journal slots/extents unavailable");
    }
    static update::RootJobRecordRequest request(update::RootJobRecordScope scope,std::size_t count=32,Profile profile=Profile::immutable_records){
        need(profile==Profile::immutable_records||profile==Profile::dispatch_v2||profile==Profile::fixed_health,"journal slot profile");
        const auto dedicated=(profile==Profile::immutable_records?0U:2U)+(profile==Profile::fixed_health?health::slots:0U);
        need(count>0&&count<=maximum_records-dedicated,"journal slot count");
        update::RootJobRecordRequest out{std::move(scope),{{"journal-binding",4096}}};
        if(profile!=Profile::immutable_records){out.records.push_back({std::string(marker_key),4096});out.records.push_back({std::string(receipt_key),4096});}
        if(profile==Profile::fixed_health){
            for(std::size_t i=0;i<health::slots;++i){out.records.push_back({health::key(i),install::max_record_bytes});}
        }
        for(std::size_t i=0;i<count;++i){out.records.push_back({key(i),payload_capacity});}
        return out;
    }
    // Reopen the Profile3 binding from its persisted install intent. A caller
    // still needs the journal receipt and independent live boot/image proofs.
    static std::shared_ptr<Publisher> open_installed(std::shared_ptr<update::RootJobRecordSession> session,
            int directory,int lease,publication::Work work={},unsigned uid=0,unsigned gid=0,
            std::shared_ptr<const Retained> retained={}){
        return open_install_recovery(std::move(session),directory,lease,{},work,uid,gid,std::move(retained));
    }
    // Before the install intent is committed, its exact preimage may be
    // reconstructed from live readback and checked against both durable hashes.
    using DisarmPlan=std::function<install::Intent(const rauc_disarm_record::Intent&)>;
    static std::shared_ptr<Publisher> open_install_recovery(std::shared_ptr<update::RootJobRecordSession> session,
            int directory,int lease,const DisarmPlan& plan,publication::Work work={},unsigned uid=0,unsigned gid=0,
            std::shared_ptr<const Retained> retained={}){
        using rauc_install_journal::Kind;
        using rauc_install_journal::Leaf;
        need(session&&session->valid(),"mapped installed session");
        const auto& scope=session->request().scope;
        const auto first=health_first+health::slots;
        need(scope.generation>0&&scope.generation<=UINT32_MAX&&session->request().records.size()>first&&
            session->request()==request(scope,session->request().records.size()-first,Profile::fixed_health),"mapped installed slot layout");
        const auto rows=session->capture(1024U*1024U,operation(work),update::RootJobRecordCapture::verify_unused_extents,
            update::RootJobRecordSpace::reserved_only);
        need(rows.ok(),"mapped installed slot capture");
        if(plan&&std::ranges::none_of(rows.records,complete)){return {};}
        const auto generation=static_cast<std::uint32_t>(scope.generation);
        const auto expected=Leaf{generation,Kind::intent}.name(),disarming=Leaf{generation,Kind::disarm_intent}.name();
        std::optional<install::Intent> installed;
        std::optional<rauc_disarm_record::Intent> disarm;
        for(std::size_t i=first;i<rows.records.size();++i){
            if(!complete(rows.records[i])){continue;}
            const auto [name,bytes]=unpack(rows.records[i].payload);
            if(plan&&name==disarming){
                need(!disarm,"mapped duplicate disarm intent");
                disarm=rauc_disarm_record::decode_intent(bytes);
                need(disarm&&rauc_disarm_record::encode(*disarm)==bytes,"mapped disarm intent codec");
            }
            if(name!=expected){continue;}
            need(!installed,"mapped duplicate installed intent");
            installed=install::decode_intent(bytes);
            need(installed&&install::encode_intent(*installed)==bytes,"mapped installed intent codec");
        }
        if(!installed&&disarm){
            installed=plan(*disarm);
            need(record::sha(install::encode_intent(*installed))==disarm->install_intent_sha256,"mapped recovered disarm plan changed");
        }
        need(installed.has_value(),"mapped installed intent absent");
        return std::make_shared<Publisher>(std::move(session),directory,lease,std::move(*installed),false,uid,gid,
            Profile::fixed_health,std::move(retained));
    }
    Publisher(std::shared_ptr<update::RootJobRecordSession> session,int directory,int lease,
              install::Intent planned,bool initialize,unsigned uid=0,unsigned gid=0,Profile profile=Profile::immutable_records,
              std::shared_ptr<const Retained> retained={})
        :session_(std::move(session)),directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),
         lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),planned_(std::move(planned)),uid_(uid),gid_(gid),profile_(profile),
         retained_(std::move(retained)){
        need(session_&&session_->valid()&&install::valid(planned_),"journal slot session/installation");
        need(!retained_||fixed_health_storage(),"history requires Profile3");
        root_=root_reader_source::stat(directory_.get());lock_=root_reader_source::stat(lease_.get());check_owner(directory,lease,uid,gid);
        const auto& scope=session_->request().scope;
        const auto checkpoint=committed_checkpoint();
        need(!checkpoint||scope.generation>checkpoint->generation,"mapped job lies inside the checkpoint prefix");
        need(scope.generation==planned_.generation&&scope.job_id==planned_.job&&scope.installation_operation==planned_.job&&
             scope.release_sha256==planned_.release_sha256&&scope.source_slot==install::slot_name(planned_.source)&&
             scope.target_slot==install::slot_name(planned_.target),"journal installation scope");
        need(session_->request().records.size()>generic_first(),"journal binding and pool required");
        const auto count=session_->request().records.size()-generic_first();
        need(session_->request()==request(scope,count,profile_),"journal exact slot profile");
        binding_=record::Json{{"format","sbk.edge.native-journal-slots"},{"version",fixed_health_storage()?3:logical_dispatch()?2:1},
            {"root_device",root_.st_dev},{"root_inode",root_.st_ino},{"lock_device",lock_.st_dev},{"lock_inode",lock_.st_ino},
            {"uid",uid_},{"gid",gid_},{"install_intent_sha256",record::sha(install::encode_intent(planned_))}}.dump()+'\n';
        auto snapshot=capture();
        if(initialize){
            for(const auto& row:snapshot.records){need(row.state==update::RootJobRecordState::unused_bytes,"journal initialization requires virgin slots");}
            need(session_->put("journal-binding",binding_).ok(),"journal binding publication");
        }else{need(snapshot.records.front().state==update::RootJobRecordState::complete_bytes&&
                   snapshot.records.front().payload==binding_,"journal binding missing/foreign");}
        (void)logical_records();
    }
    ~Publisher() override{anchor_->owner=nullptr;}
    bool logical_storage() const noexcept override{return true;}
    bool logical_dispatch() const noexcept override{return profile_!=Profile::immutable_records;}
    bool fixed_health_storage() const noexcept override{return profile_==Profile::fixed_health;}
    const install::Intent& planned_install() const noexcept { return planned_; }
    std::shared_ptr<update::RootJobRecordSession> activation_records() const override{return session_;}
    std::optional<publication::CheckpointView> committed_checkpoint() const override {
        return retained_?retained_->committed_checkpoint():std::nullopt;
    }
    std::optional<publication::HealthCheckpointView> committed_health_checkpoint() const override {
        return retained_?retained_->committed_health_checkpoint():std::nullopt;
    }
    bool supports_health_placement() const noexcept override{return !fixed_health_storage();}
    std::unique_ptr<publication::DispatchResource> reserve_dispatch(const std::string&,bool,publication::Work={}) override;
    void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override{
        need(!health_placement_pending_&&session_->valid()&&uid==uid_&&gid==gid_,"journal slot owner/session");
        const auto root=root_reader_source::stat(directory),lock=root_reader_source::stat(lease);struct stat named{};
        need(root_reader_source::same(root,root_)&&root_reader_source::same(lock,lock_)&&S_ISDIR(root.st_mode)&&
             root.st_uid==uid_&&root.st_gid==gid_&&(root.st_mode&07777)==0700&&
             !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&root_reader_source::same(lock,named)&&
             S_ISREG(lock.st_mode)&&lock.st_uid==uid_&&lock.st_gid==gid_&&(lock.st_mode&07777)==0600&&
             lock.st_nlink==1&&lock.st_size==0&&!::flock(lease,LOCK_EX|LOCK_NB),"journal slot root/lock changed");
    }
    publication::Records logical_records() const override{
        const auto rows=capture_bound();auto logical=decode(rows);auto all=baseline();merge(all,logical);
        project_records(logical,all,rows);
        validate_inventory(all);
        if(retained_){merge(logical,retained_->records_);}
        return logical;
    }
    class ActivationSource final {
    public:
        const publication::Records& records() const noexcept { return records_; }
        ActivationSource(const ActivationSource&) = delete;
        ActivationSource& operator=(const ActivationSource&) = delete;
    private:
        friend class Publisher;
        ActivationSource(std::shared_ptr<const Anchor> owner, ActivationInputs inputs, publication::Records records)
            :owner_(std::move(owner)),inputs_(std::move(inputs)),records_(std::move(records)) {}
        const std::shared_ptr<const Anchor> owner_;
        const ActivationInputs inputs_;
        const publication::Records records_;
        mutable bool valid_ = true;
    };

    // A Root activation preimage for this actor's installed session. A later
    // cut still measures every physical input before using its logical proof.
    std::shared_ptr<const ActivationSource> pin_activation_source(const update::UpdateWindow& window, publication::Work work,
            bool pin_reserved = false) const {
        need(fixed_health_storage(), "foreground activation requires reserved slots");
        auto captured = capture_activation(window, work, nullptr, {}, pin_reserved);
        const auto& reserved = captured.reserved_pin ? captured.reserved_pin->snapshot() : captured.reserved;
        auto logical = decode(reserved);
        auto all = captured.physical;
        if (retained_) { merge(all, retained_->records_); }
        merge(all, logical);
        project_records(logical, all, reserved);
        (void)inventory::classify(all, {}, inventory::FormatSet::fallback_install, captured.lineage, captured.health);
        if (retained_) { merge(logical, retained_->records_); }
        require_activation_live(window, work);
        return std::shared_ptr<const ActivationSource>(new ActivationSource(anchor_, std::move(captured), std::move(logical)));
    }

    void check_activation_source(const ActivationSource& pinned, const update::UpdateWindow& window, publication::Work work,
            rauc_health_window::ForegroundTimings* timing = nullptr) const {
        need(pinned.owner_ == anchor_ && pinned.valid_, "foreign or fenced activation source");
        try {
            const auto& expected = pinned.inputs_;
            const auto current = capture_activation(window, work, timing, expected.reserved_pin);
            if (timing) { timing->mark("activation_exact"); }
            // Both views have just been checked against their live head and
            // bank. Pointer equality names the same immutable owner views.
            const auto boundary = [](const auto& view) { return view ? &view->boundary : nullptr; };
            const auto same_record = [](const auto& a, const auto& b) {
                return a.state == b.state && a.payload == b.payload;
            };
            const bool same_reserved = expected.reserved_pin ? current.reserved_pin == expected.reserved_pin :
                std::ranges::equal(current.reserved.records, expected.reserved.records, same_record);
            need(current.identities == expected.identities && current.physical == expected.physical &&
                boundary(current.lineage) == boundary(expected.lineage) && boundary(current.health) == boundary(expected.health) &&
                same_reserved,
                "foreground activation source changed");
            require_activation_live(window, work);
        } catch (...) {
            pinned.valid_ = false;
            throw;
        }
    }
    void check_fixed_health_install() const override{
        if(fixed_health_storage()){check_install_capacity(planned_,rauc_install_journal::FallbackPolicy::supported,0);}
    }
    void check_install_capacity(const install::Intent& before_disarm,rauc_install_journal::FallbackPolicy fallback,
                                std::size_t health_records) const override{
        auto expected=planned_;
        expected.nor_before=before_disarm.nor_before;
        need(expected==before_disarm,"mapped health bank installation scope");

        const auto rows=capture_bound();
        auto logical=decode(rows);
        auto all=baseline();
        merge(all,logical);
        project_records(logical,all,rows);
        validate_inventory(all);
        need(!all.contains(activation_name(true))&&std::none_of(all.begin(),all.end(),[](const auto& entry){
            return entry.first.ends_with(".next");
        }),"mapped install capacity requires clean journal before activation");
        if(logical_dispatch()){
            need(!complete(rows.records[1])&&!complete(rows.records[2]),"mapped install dispatch resources already used");
        }
        const auto missing_intents_and_receipts=std::count_if(install_records.begin(),install_records.end(),[&](const auto kind){
            const auto name=rauc_install_journal::Leaf{planned_.generation,kind}.name();
            const auto entry=all.find(name);
            if(entry==all.end()){return true;}
            validate_scope(name,entry->second);
            return false;
        });
        const auto missing_records=static_cast<std::size_t>(missing_intents_and_receipts)+1U; // Activation terminal.
        const auto missing_generic=missing_records-static_cast<std::size_t>(logical_dispatch());
        std::size_t unused{};
        for(std::size_t i=generic_first();i<rows.records.size();++i){
            unused+=rows.records[i].state==update::RootJobRecordState::unused_bytes;
        }
        std::size_t fallback_slots{};
        if(fallback==rauc_install_journal::FallbackPolicy::supported){
            if(fixed_health_storage()){
                need(!health_records,"fixed health profile owns its health storage");
                health_records=health::maximum_boots*5U;
            }
            check_fallback_quota(all.size(),missing_records,health_records);
            fallback_slots=fallback_margin;
        }
        need(unused>=missing_generic+fallback_slots&&session_->check().ok(),
            "mapped install and fallback journal slots/extents unavailable");
    }
    void check_completion_capacity() const override{
        const auto rows=capture_bound();std::size_t unused{};
        for(std::size_t i=generic_first();i<rows.records.size();++i){unused+=rows.records[i].state==update::RootJobRecordState::unused_bytes;}
        need(unused>=completion_records&&(fixed_health_storage()||session_->check().ok()),"journal completion slots/extents unavailable");
        (void)logical_records();
    }
    void check_health_completion_capacity(std::string_view operation) const override{
        if(!fixed_health_storage()){check_completion_capacity();return;}
        const auto rows=capture_bound({},update::RootJobRecordSpace::preserve_floor);
        const auto payloads=health_payloads(rows);
        const auto view=decoded_health(payloads);
        const auto boot=std::find_if(view.boots.begin(),view.boots.end(),[&](const auto& row){return row.operation==operation;});
        need(!operation.empty()&&boot!=view.boots.end(),"fixed health operation unavailable");
        const auto index=static_cast<std::size_t>(boot-view.boots.begin());
        for(const auto role:{health::Role::receipt,health::Role::outcome,health::Role::good}){
            need(payloads[health::position(index,role)].empty(),"fixed health completion slot already consumed");
        }
    }
    bool publish(const std::string& target,const std::string& bytes,const publication::CanReplace& replace,const publication::Cut& cut) override{
        (void)replace;bounds(target,bytes);
        need(!retained_||!retained_->records_.contains(target),"retained record cannot be republished");
        need(!logical_dispatch()||target!=activation_name(false),"mapped protocol2 terminal requires dedicated resource");
        const auto rows=capture_bound();auto logical=decode(rows);auto all=baseline();merge(all,logical);
        project_records(logical,all,rows);
        for(const auto& [name,value]:all){(void)value;need(!name.ends_with(".next"),"mapped journal requires staging cancellation");}
        if(fixed_health_storage()){
            if(const auto role=health::role(target)){return publish_health(*role,target,bytes,rows,all,logical,cut);}
        }
        using rauc_install_journal::Kind;
        using Space=update::RootJobRecordSpace;
        const auto space=fixed_health_storage()&&(target.starts_with("fallback-")||
            target==rauc_install_journal::Leaf{planned_.generation,Kind::receipt}.name()||
            target==rauc_install_journal::Leaf{planned_.generation,Kind::disarm_receipt}.name())?
            Space::reserved_only:Space::preserve_floor;
        const auto existing=all.find(target);
        if(existing!=all.end()){
            need(existing->second==bytes,"immutable mapped journal record");
            if(logical.contains(target)){
                for(std::size_t i=generic_first();i<rows.records.size();++i){
                    if(rows.records[i].state==update::RootJobRecordState::complete_bytes&&unpack(rows.records[i].payload).first==target){
                        need(session_->put(key(i-generic_first()),rows.records[i].payload,{},space).ok(),"mapped retry durability");break;
                    }
                }
            }else{rauc_atomic_file::synchronize(directory_.get(),target,bytes,uid_,gid_);}
            (void)logical_records();return false;
        }
        validate_scope(target,bytes);need(all.size()<rauc_install_journal::native_journal_entries,"mapped journal logical quota");
        all.emplace(target,bytes);validate_inventory(all);
        std::size_t next=rows.records.size();
        for(std::size_t i=generic_first();i<rows.records.size();++i){if(rows.records[i].state==update::RootJobRecordState::unused_bytes){next=i;break;}}
        need(next<rows.records.size(),"mapped journal pool exhausted");
        std::string payload;payload.push_back(static_cast<char>(target.size()>>8));payload.push_back(static_cast<char>(target.size()&255));
        payload+=target;payload+=bytes;
        need(session_->put(key(next-generic_first()),payload,{},space).ok(),"mapped journal write/durability");
        (void)logical_records();
        // No create/rename occurs here. Do not report fictional cut points.
        if(cut){cut(publication::Step::directory_synced);}return true;
    }
    void place_health_record(const publication::HealthPlacement& move,const publication::Cut& cut) override{
        need(supports_health_placement(),"fixed health profile does not move reserved files");
        const std::string target(move.target);
        bounds(target,move.bytes);
        need(move.generation==planned_.generation&&(target.starts_with("healthy-")||target.starts_with("health-plan-")||
            target.starts_with("last-good-")),"mapped health placement scope");
        const auto rows=capture_bound();
        auto logical=decode(rows);
        inventory::FileIdentities expected_ids;
        auto expected=physical(&expected_ids);
        auto all=expected;
        merge(all,logical);
        project_dispatch(logical,all,rows);
        need(all.size()<rauc_install_journal::native_journal_entries&&
            all.emplace(target,move.bytes).second,"mapped health placement target unavailable");
        validate_inventory(all);

        const std::string source(move.source);
        const auto moved=check_health_source(move,source);
        need(expected.emplace(target,move.bytes).second&&expected_ids.emplace(target,moved).second,"mapped health placement duplicate");
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        need(!::syscall(SYS_renameat2,move.directory,source.c_str(),directory_.get(),target.c_str(),RENAME_NOREPLACE),
            "mapped health placement no-replace move");
        // An interrupted move needs a fresh journal view, even on coarse timestamps.
        health_placement_pending_=true;
        if(cut){cut(publication::Step::renamed);}
        need(!::fsync(directory_.get())&&!::fsync(move.directory),"mapped health placement directory sync");
        const auto refreshed=root_reader_source::stat(directory_.get());
        need(refreshed.st_dev==root_.st_dev&&refreshed.st_ino==root_.st_ino&&refreshed.st_mode==root_.st_mode&&
            refreshed.st_uid==uid_&&refreshed.st_gid==gid_&&refreshed.st_nlink==root_.st_nlink,"mapped health placement journal replaced");
        inventory::FileIdentities actual_ids;
        const auto actual=physical(&actual_ids);
        struct stat source_after{};
        const bool source_removed=::fstatat(move.directory,source.c_str(),&source_after,AT_SYMLINK_NOFOLLOW)<0&&errno==ENOENT;
        need(actual==expected&&actual_ids==expected_ids&&root_reader_source::same(refreshed,root_reader_source::stat(directory_.get()))&&
            root_reader_source::same(lock_,root_reader_source::stat(lease_.get()))&&source_removed,"mapped health placement changed other journal state");
        root_=refreshed;
        health_placement_pending_=false;
        if(cut){cut(publication::Step::directory_synced);}
    }
private:
    using Kind=rauc_install_journal::Kind;
    static constexpr std::array install_records{Kind::disarm_intent,Kind::disarm_receipt,Kind::intent,Kind::receipt,Kind::activation_intent};
    // The final fallback observation still needs the completion margin.
    static constexpr auto fallback_margin=completion_records+install::max_boot_attempts-1U;
    static void check_fallback_quota(std::size_t names,std::size_t install_missing,std::size_t health_missing){
        constexpr auto ready=rauc_install_journal::native_health_ready_entries;
        need(names<=ready&&install_missing<=ready-names&&install::max_boot_attempts<=ready-names-install_missing&&
             health_missing<=ready-names-install_missing-install::max_boot_attempts,"mapped fallback journal entry quota");
    }
    static constexpr std::string_view marker_key="journal-dispatch-marker",receipt_key="journal-dispatch-receipt";
    static storage::FileOperation operation(const publication::Work& work){return {work.deadline,work.stop,work.admitted,work.admission_context};}
    static constexpr std::size_t health_first=3;
    std::size_t generic_first() const noexcept{
        return fixed_health_storage()?health_first+health::slots:logical_dispatch()?health_first:1U;
    }
    static bool complete(const update::RootJobRecordRead& row){return row.state==update::RootJobRecordState::complete_bytes;}
    std::string activation_name(bool intent,bool staging=false) const{
        return rauc_install_journal::Leaf{planned_.generation,intent?rauc_install_journal::Kind::activation_intent:rauc_install_journal::Kind::activation_receipt}.name(staging);
    }
    static std::string key(std::size_t index){
        need(index<maximum_records,"journal slot index");
        auto number=std::to_string(index);return "journal"+std::string(3-number.size(),'0')+number;
    }
    static void bounds(std::string_view name,std::string_view bytes){
        need(!name.empty()&&name.size()<=maximum_name&&name.ends_with(".json")&&
             name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.")==name.npos&&
             name!="owner.lock"&&!bytes.empty()&&bytes.size()<=install::max_record_bytes,"mapped journal record bound");
    }
    static std::pair<std::string,std::string> unpack(std::string_view bytes){
        need(bytes.size()>=3,"mapped journal inner header");
        const auto size=static_cast<std::size_t>(static_cast<unsigned char>(bytes[0]))*256+static_cast<unsigned char>(bytes[1]);
        need(size&&size<=maximum_name&&bytes.size()>2+size,"mapped journal inner length");
        const auto name=bytes.substr(2,size),body=bytes.substr(2+size);bounds(name,body);return {std::string(name),std::string(body)};
    }
    void validate_scope(const std::string& name,const std::string& bytes) const{
        const auto value=record::Json::parse(bytes,nullptr,false);need(value.is_object(),"mapped journal JSON");
        if(value.contains("generation")){need(value.at("generation")==planned_.generation,"mapped journal generation scope");}
        if(name.starts_with("install-")&&name.ends_with("-intent.json")){
            const auto intent=install::decode_intent(bytes);need(intent&&*intent==planned_,"mapped journal planned installation");
        }
        if(name.starts_with("disarm-")&&name.ends_with("-intent.json")){
            const auto intent=rauc_disarm_record::decode_intent(bytes);
            need(intent&&intent->install_intent_sha256==record::sha(install::encode_intent(planned_))&&intent->source==planned_.source,
                 "mapped journal disarm installation binding");
        }
        if(name.starts_with("activation-")&&name.ends_with("-intent.json")){
            const auto intent=rauc_activation_record::decode_intent(bytes);
            need(intent&&intent->version==(logical_dispatch()?2U:1U),"mapped activation profile mismatch");
        }
        need(!logical_dispatch()||name!=activation_name(false),"mapped protocol2 terminal requires dedicated resource");
        if(name.starts_with("health-plan-")){
            const auto plan=rauc_health_plan_record::decode(bytes);
            need(plan&&plan->expected.generation==planned_.generation,"mapped health generation scope");
        }
    }
    update::RootJobRecordSnapshot capture(publication::Work work={},std::optional<update::RootJobRecordSpace> space={}) const{
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        const auto mode=fixed_health_storage()?update::RootJobRecordCapture::verify_unused_extents:update::RootJobRecordCapture::contents;
        auto rows=session_->capture(1024U*1024U,operation(work),mode,space.value_or(completion_space()));need(rows.ok(),"journal slot capture failed");return rows;
    }
    update::RootJobRecordSnapshot capture_bound(publication::Work work={},std::optional<update::RootJobRecordSpace> space={}) const{
        auto rows=capture(work,space);need(rows.records.front().state==update::RootJobRecordState::complete_bytes&&
             rows.records.front().payload==binding_,"journal slot binding changed");return rows;
    }
    void require_activation_live(const update::UpdateWindow& window, const publication::Work& work) const {
        check_owner(directory_.get(), lease_.get(), uid_, gid_);
        need(window.live() && !work.stop.stop_requested() && std::chrono::steady_clock::now() < work.deadline &&
            (!work.admitted || work.admitted(work.admission_context)), "foreground activation source expired");
    }
    ActivationInputs capture_activation(const update::UpdateWindow& window, publication::Work work,
            rauc_health_window::ForegroundTimings* timing,
            const std::shared_ptr<const update::RootJobRecordCapturePin>& prior, bool pin_reserved = false) const {
        require_activation_live(window, work);
        if (timing) { timing->mark("activation_capture"); }
        ActivationInputs inputs;
        if (prior) {
            need(session_->verify_capture(*prior, operation(work)).ok(), "foreground activation reserved pin changed");
            inputs.reserved_pin = prior;
        } else if (pin_reserved) {
            auto captured = session_->pin_capture(1024U*1024U, operation(work), completion_space());
            need(captured.ok() && captured.pin, "foreground activation reserved pin unavailable");
            const auto& bound = captured.pin->snapshot().records.front();
            need(bound.state == update::RootJobRecordState::complete_bytes && bound.payload == binding_,
                "journal slot binding changed");
            inputs.reserved_pin = std::move(captured.pin);
        } else {
            inputs.reserved = capture_bound(work);
        }
        if (timing) { timing->mark("activation_physical"); }
        inputs.physical = physical(&inputs.identities);
        if (timing) { timing->mark("activation_frontier"); }
        if (retained_) {
            retained_->check_owner(directory_.get(), lease_.get(), uid_, gid_);
            if (retained_->checkpoint_) {
                retained_->checkpoint_->check(window);
                if (const auto& value = retained_->checkpoint_->checkpoint()) {
                    inputs.lineage.emplace(value->boundary, value->sha256, value->generation, value->format_version);
                }
            }
            if (retained_->health_) {
                inputs.health.emplace(retained_->health_->frontier(window).boundary());
            }
        }
        require_activation_live(window, work);
        return inputs;
    }
    publication::Records decode(const update::RootJobRecordSnapshot& rows) const{
        publication::Records out;
        for(std::size_t i=generic_first();i<rows.records.size();++i){
            if(rows.records[i].state==update::RootJobRecordState::unused_bytes){continue;}
            auto [name,bytes]=unpack(rows.records[i].payload);validate_scope(name,bytes);
            need(!fixed_health_storage()||!health::role(name),"fixed health record in generic journal slot");
            need(out.emplace(std::move(name),std::move(bytes)).second,"duplicate mapped logical record");
        }
        return out;
    }
    static health::Payloads health_payloads(const update::RootJobRecordSnapshot& rows){
        health::Payloads payloads;
        for(std::size_t i=0;i<health::slots;++i){payloads[i]=rows.records.at(health_first+i).payload;}
        return payloads;
    }
    health::View decoded_health(const health::Payloads& payloads) const{
        // Every caller has a fresh, fully verified physical capture. Only
        // deterministic decoding is reused for exactly equal payload bytes;
        // storage identity, extents, inventory and deadlines are never cached.
        if(health_decoding_&&std::equal(payloads.begin(),payloads.end(),health_decoding_->bytes.begin(),
                [](std::string_view current,const std::string& prior){return current==std::string_view(prior);})){return health_decoding_->view;}
        health_decoding_.reset(); // A changed or rejected input cannot retain a usable prior decode.
        auto view=health::inspect(payloads,planned_);
        HealthDecoding decoded;
        for(std::size_t i=0;i<health::slots;++i){decoded.bytes[i]=payloads[i];}
        decoded.view=std::move(view);
        health_decoding_=std::move(decoded);
        return health_decoding_->view;
    }
    void require_activated(const publication::Records& all) const{
        const auto entry=all.find(activation_name(false));
        const auto receipt=entry==all.end()?std::nullopt:rauc_activation_record::decode_receipt(entry->second);
        need(receipt&&receipt->outcome==rauc_activation_record::Readback::activated,"fixed health requires activated generation");
    }
    void project_records(publication::Records& logical,publication::Records& all,const update::RootJobRecordSnapshot& rows) const{
        project_dispatch(logical,all,rows);
        if(fixed_health_storage()){
            const auto view=decoded_health(health_payloads(rows));
            if(!view.records.empty()){require_activated(all);}
            merge(all,view.records);
            merge(logical,view.records);
        }
    }
    bool publish_health(health::Role role,const std::string& target,const std::string& bytes,const update::RootJobRecordSnapshot& rows,
                        publication::Records& all,const publication::Records& logical,const publication::Cut& cut){
        require_activated(all);
        auto payloads=health_payloads(rows);
        const auto current=decoded_health(payloads);
        const auto index=health::destination(role,target,bytes,current,planned_);
        const bool fresh=payloads[index].empty();
        if(fresh){
            need(all.size()<rauc_install_journal::native_journal_entries&&all.emplace(target,bytes).second,"fixed health namespace capacity or duplicate");
        }else{need(logical.contains(target)&&payloads[index]==bytes,"immutable fixed health slot");}
        payloads[index]=bytes;
        const auto proposed=health::inspect(payloads,planned_);
        const auto projected=proposed.records.find(target);
        need(projected!=proposed.records.end()&&projected->second==bytes,"fixed health record name binding");
        validate_inventory(all);
        using Space=update::RootJobRecordSpace;
        const bool new_work=fresh&&(role==health::Role::admission||role==health::Role::intent||role==health::Role::plan);
        const auto space=new_work?Space::preserve_floor:Space::reserved_only;
        need(session_->put(health::key(index),bytes,{},space).ok(),"fixed health write/durability");
        (void)logical_records();
        if(fresh&&cut){cut(publication::Step::directory_synced);}
        return fresh;
    }
    void project_dispatch(publication::Records& logical,publication::Records& all,const update::RootJobRecordSnapshot& rows) const{
        if(!logical_dispatch()){return;}
        const auto& marker=rows.records[1];const auto& receipt=rows.records[2];
        if(!complete(marker)&&!complete(receipt)){return;}
        const auto found=all.find(activation_name(true));
        need(found!=all.end(),"dispatch marker without activation intent");
        const auto intent=rauc_activation_record::decode_intent(found->second);
        need(intent&&intent->version==2&&intent->generation==planned_.generation&&complete(marker)&&
             rauc_activation_record::matches_dispatch(found->second,marker.payload),"dispatch marker binding");
        std::string name=activation_name(false,true),bytes=marker.payload;
        if(complete(receipt)){
            const auto value=rauc_activation_record::decode_receipt(receipt.payload);
            need(value&&rauc_activation_record::matches(found->second,*value)&&rauc_activation_record::encode(*value)==receipt.payload,
                 "dispatch terminal receipt binding");name=activation_name(false);bytes=receipt.payload;
        }
        need(!all.contains(activation_name(false))&&!all.contains(activation_name(false,true)),"duplicate physical/generic dispatch record");
        need(all.emplace(name,bytes).second&&logical.emplace(name,std::move(bytes)).second,"duplicate dispatch projection");
        need(all.size()<=rauc_install_journal::native_journal_entries,"dispatch projected journal quota");
    }
    update::RootJobRecordSnapshot inspect_dispatch(std::string_view expected,publication::Work work) const{
        need(logical_dispatch(),"dispatch profile not enabled");auto rows=capture_bound(work);
        auto logical=decode(rows);auto all=baseline();merge(all,logical);project_records(logical,all,rows);
        const auto found=all.find(activation_name(true));
        need(found!=all.end()&&found->second==expected,"dispatch immutable intent changed");
        const auto intent=rauc_activation_record::decode_intent(expected);need(intent&&intent->version==2,"dispatch intent protocol");
        validate_inventory(all);return rows;
    }
    platform::FileNodeId check_health_source(const publication::HealthPlacement& move,const std::string& source) const{
        need(source.size()<=maximum_name&&source.starts_with('s')&&source.ends_with(".reserve")&&
            source.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-.")==source.npos,"mapped health placement source name");
        const auto parent=root_reader_source::stat(move.directory),held=root_reader_source::stat(move.lease);
        struct stat named{};
        need(S_ISDIR(parent.st_mode)&&parent.st_uid==uid_&&parent.st_gid==gid_&&(parent.st_mode&07777)==0700&&
            parent.st_dev==root_.st_dev&&parent.st_ino!=root_.st_ino&&root_reader_source::same_mount(move.directory,directory_.get())&&
            S_ISREG(held.st_mode)&&held.st_uid==uid_&&held.st_gid==gid_&&
            (held.st_mode&07777)==0600&&held.st_size==0&&held.st_nlink==1&&!::flock(move.lease,LOCK_EX|LOCK_NB)&&
            !::fstatat(move.directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&root_reader_source::same(held,named),
            "mapped health placement resource owner");
        const auto file=root_reader_source::stat(move.file);
        need(S_ISREG(file.st_mode)&&file.st_uid==uid_&&file.st_gid==gid_&&(file.st_mode&07777)==0600&&file.st_nlink==1&&
            file.st_dev==root_.st_dev&&file.st_size==static_cast<off_t>(move.bytes.size()),"mapped health placement file protection");
        std::string bytes(move.bytes.size(),'\0');
        need(root_reader_source::read_at(move.file,0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()})&&bytes==move.bytes&&
            root_reader_source::same(file,root_reader_source::stat(move.file))&&
            !::fstatat(move.directory,source.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&root_reader_source::same(file,named),
            "mapped health placement file changed");
        return {static_cast<std::uint64_t>(file.st_dev),static_cast<std::uint64_t>(file.st_ino)};
    }
    publication::Records physical(inventory::FileIdentities* identities=nullptr) const{
        return inventory::capture_files(directory_.get(),lease_.get(),uid_,gid_,identities);
    }
    publication::Records baseline() const{
        auto out=physical();
        if(retained_){
            retained_->check_owner(directory_.get(),lease_.get(),uid_,gid_);
            merge(out,retained_->records_);
        }
        return out;
    }
    void validate_inventory(const publication::Records& files) const {
        // Obtain the actual checkpoint on every call. Cached parsing cannot
        // replace its reader/owner checks or a fresh physical record capture.
        const auto checkpoint=committed_checkpoint();
        const auto health=committed_health_checkpoint();
        if(health){
            (void)inventory::classify(files,{},inventory::FormatSet::fallback_install,checkpoint,health);return;
        }
        if(!fixed_health_storage()){
            (void)inventory::classify(files,{},inventory::FormatSet::fallback_install,checkpoint);return;
        }
        const auto identity=checkpoint?std::optional(CheckpointIdentity{
            std::string(checkpoint->sha256),checkpoint->generation,checkpoint->version}):std::nullopt;
        if(inventory_validation_&&inventory_validation_->checkpoint==identity&&inventory_validation_->files==files){return;}
        inventory_validation_.reset();
        (void)inventory::classify(files,{},inventory::FormatSet::fallback_install,checkpoint);
        // Only deterministic validation of owned, exact bytes is retained.
        // Staging is always classified afresh, including recovery observations.
        if(std::none_of(files.begin(),files.end(),[](const auto& entry){return entry.first.ends_with(".next");})){
            inventory_validation_=InventoryValidation{files,identity};
        }
    }
    static void merge(publication::Records& physical,const publication::Records& logical){
        for(const auto& [name,bytes]:logical){need(physical.emplace(name,bytes).second,"duplicate mapped/physical record");}
        need(physical.size()<=rauc_install_journal::native_journal_entries,"mapped native journal quota");
    }
    std::shared_ptr<update::RootJobRecordSession> session_;
    update::RootJobRecordSpace completion_space() const noexcept{
        using Space=update::RootJobRecordSpace;
        return fixed_health_storage()?Space::reserved_only:Space::preserve_floor;
    }
    Fd directory_,lease_;
    const install::Intent planned_;
    const unsigned uid_,gid_;
    struct stat root_{},lock_{};
    const Profile profile_;
    const std::shared_ptr<const Retained> retained_;
    struct HealthDecoding {
        std::array<std::string,health::slots> bytes; // Own bytes; Payloads itself borrows string_views.
        health::View view;
    };
    mutable std::optional<HealthDecoding> health_decoding_;
    struct CheckpointIdentity {
        std::string sha256;
        std::uint32_t generation{};
        unsigned version{};
        bool operator==(const CheckpointIdentity&) const=default;
    };
    struct InventoryValidation {
        publication::Records files;
        std::optional<CheckpointIdentity> checkpoint;
    };
    mutable std::optional<InventoryValidation> inventory_validation_;
    bool health_placement_pending_{};
    std::string binding_;
    const std::shared_ptr<Anchor> anchor_=std::make_shared<Anchor>(Anchor{this});
    class DispatchSlot final:public publication::DispatchResource {
    public:
        DispatchSlot(Publisher& owner,std::string intent,const update::RootJobRecordSnapshot& rows)
            :anchor_(owner.anchor_),intent_(std::move(intent)),marker_(owner.session_->inventory().records[2]),
             receipt_(owner.session_->inventory().records[3]),published_(complete(rows.records[1])),consumed_(complete(rows.records[2])){}
        const platform::ReservedRecordIdentity& marker_inventory() const noexcept override{return marker_;}
        const platform::ReservedRecordIdentity& receipt_inventory() const noexcept override{return receipt_;}
        bool published() const noexcept override{return published_;}
        bool consumed() const noexcept override{return consumed_;}
        void check_pinned_owner(const publication::Publisher& expected,int directory,int lease,unsigned uid,unsigned gid,
                                std::string_view intent,publication::Work work={}) const override{
            auto& parent=owner();
            need(&expected==&parent&&parent.session_->valid()&&!work.stop.stop_requested()&&
                std::chrono::steady_clock::now()<work.deadline&&(!work.admitted||work.admitted(work.admission_context)),
                "dispatch publisher/session/window changed");
            parent.check_owner(directory,lease,uid,gid);
            need(intent_==intent&&marker_==parent.session_->inventory().records[2]&&
                receipt_==parent.session_->inventory().records[3],"dispatch pinned intent/inventory changed");
            need(parent.session_->valid()&&!work.stop.stop_requested()&&std::chrono::steady_clock::now()<work.deadline,
                "dispatch pinned owner check expired");
        }
        void check(int directory,int lease,unsigned uid,unsigned gid,std::string_view expected,publication::Work work={}) const override{
            auto& parent=owner();parent.check_owner(directory,lease,uid,gid);need(intent_==expected,"dispatch resource foreign intent");
            refresh(parent.inspect_dispatch(intent_,work));
            need(marker_==parent.session_->inventory().records[2]&&receipt_==parent.session_->inventory().records[3],"dispatch original inventory changed");
        }
        bool publish_marker(const publication::Cut& cut,publication::Work work={}) const override{
            auto& parent=owner();const auto rows=parent.inspect_dispatch(intent_,work);refresh(rows);
            need(!consumed_,"dispatch terminal cannot grant again");
            const auto marker=rauc_activation_record::dispatch_pending(intent_);
            if(published_){
                need(parent.session_->put(marker_key,marker,operation(work),parent.completion_space()).ok(),"dispatch marker durability confirmation");
                return false;
            }
            need(parent.session_->check(operation(work)).ok(),"dispatch actual unused capacity");
            auto logical=parent.decode(rows);auto all=parent.baseline();merge(all,logical);
            need(all.size()<rauc_install_journal::native_journal_entries&&all.emplace(parent.activation_name(false,true),marker).second,
                 "dispatch namespace capacity");
            parent.validate_inventory(all);
            need(parent.session_->put(marker_key,marker,operation(work)).ok(),"dispatch marker write/durability");
            refresh(parent.inspect_dispatch(intent_,work));
            if(cut){cut(publication::Step::directory_synced);}return true;
        }
        void finish(std::string_view bytes,const publication::Cut& cut,publication::Work work={}) const override{
            auto& parent=owner();const auto rows=parent.inspect_dispatch(intent_,work);refresh(rows);
            const auto value=rauc_activation_record::decode_receipt(bytes);
            need(published_&&value&&rauc_activation_record::matches(intent_,*value)&&rauc_activation_record::encode(*value)==bytes,
                 "dispatch receipt requires bound durable marker");
            if(consumed_){need(rows.records[2].payload==bytes,"immutable dispatch receipt");}
            need(parent.session_->put(receipt_key,bytes,operation(work),parent.completion_space()).ok(),"dispatch receipt write/durability");
            refresh(parent.inspect_dispatch(intent_,work));if(cut){cut(publication::Step::directory_synced);}
        }
    private:
        Publisher& owner() const{need(anchor_->owner!=nullptr,"dispatch adapter owner closed");return *anchor_->owner;}
        void refresh(const update::RootJobRecordSnapshot& rows) const{published_=complete(rows.records[1]);consumed_=complete(rows.records[2]);}
        const std::shared_ptr<Anchor> anchor_;
        const std::string intent_;
        const platform::ReservedRecordIdentity marker_,receipt_;
        mutable bool published_{},consumed_{};
    };
};
inline std::unique_ptr<publication::DispatchResource> Publisher::reserve_dispatch(const std::string& intent,bool recovering,publication::Work work){
    const auto rows=inspect_dispatch(intent,work);
    if(!recovering){need(!complete(rows.records[1])&&!complete(rows.records[2]),"dispatch reservation requires ungranted intent");}
    if(!recovering||!fixed_health_storage()){
        need(session_->check(operation(work)).ok(),"dispatch preinstalled capacity check");
    }
    return std::make_unique<DispatchSlot>(*this,intent,rows);
}
inline std::shared_ptr<Retained> Retained::open(update::RootJobRecordStore& store,std::string_view current,
        int directory,int lease,publication::Work work,unsigned uid,unsigned gid,
        std::shared_ptr<const rauc_lineage_checkpoint::Reader> checkpoint,const HealthRoots& health_roots,Capture capture) {
    const storage::FileOperation operation{work.deadline,work.stop,work.admitted,work.admission_context};
    const auto active=checkpoint?checkpoint->checked_view():std::nullopt;
    const auto boundary=active?active->generation:0U;
    const auto* retirement=active&&checkpoint->checkpoint()->retirement ? &*checkpoint->checkpoint()->retirement : nullptr;
    std::vector<update::RootJobRecordRetirement> released;
    if(retirement){
        released.reserve(retirement->reservations.size());
        for(const auto& row:retirement->reservations){released.push_back({row.record_id,row.records});}
    }
    auto history=store.open_retained(current,operation,released);
    need(history.ok(),"retained journal reservation unavailable");
    std::ranges::sort(history.sessions,{},[](const auto& item){return item->request().scope.generation;});
    std::shared_ptr<Retained> retained;
    if(checkpoint&&!active){retained=std::shared_ptr<Retained>(new Retained(directory,lease,uid,gid,{},checkpoint));}
    std::uint64_t previous=retirement?boundary:0U;
    std::set<std::string> used_health_roots;
    std::optional<RetirementHistory> retirement_history;
    if(capture==Capture::retirement_history&&!health_roots.empty()){retirement_history.emplace();}
    const auto collect=[&](const publication::Records& records){
        if(!retirement_history){return;}
        for(const auto& [name,bytes]:records){
            const auto [row,inserted]=retirement_history->records.emplace(name,bytes);
            need(inserted||row->second==bytes,"retirement history witness changed");
        }
    };
    std::string predecessor_last_good;
    bool checkpoint_selected=retirement!=nullptr;
    if(retirement){retained=std::shared_ptr<Retained>(new Retained(directory,lease,uid,gid,{},checkpoint));}
    const auto select_checkpoint=[&] {
        if(!active||checkpoint_selected){return;}
        if(retained){
            need(previous==boundary,"checkpoint retained prefix is incomplete");
            need(predecessor_last_good==active->boundary.state().latest_good->bytes,
                "checkpoint differs from retained terminal last-good");
            for(const auto& [name,expected]:checkpoint->checkpoint()->witnesses){
                const auto actual=retained->records_.find(name);
                need(actual!=retained->records_.end()&&actual->second==expected,"checkpoint differs from retained predecessor witnesses");
            }
        }
        retained=std::shared_ptr<Retained>(new Retained(directory,lease,uid,gid,{},checkpoint));
        checkpoint_selected=true;
    };
    for(auto& session:history.sessions){
        const auto& scope=session->request().scope;
        const auto generation=scope.generation;
        if(retirement&&generation<=boundary){
            const auto expected=std::ranges::find(retirement->reservations,generation,&rauc_lineage_checkpoint::RetiredReservation::generation);
            need(expected!=retirement->reservations.end() && scope.job_id==expected->job && scope.reservation_id==expected->record_id,
                 "unrecorded reservation inside retired lineage prefix");
            const auto identity=session->inspect_retention_binding(operation);
            need(identity.ok() && identity.binding==expected->records,"retired lineage reservation identity changed");
            continue;
        }
        need(generation>previous,"duplicate retained generation");
        if(active&&generation>boundary){select_checkpoint();}
        auto source=sbk::edge::rauc_journal_slots::Publisher::open_installed(
            std::move(session),directory,lease,work,uid,gid,retained);
        const rauc_install_journal::Journal reader(directory,lease,rauc_install_journal::DisarmPolicy::required,uid,gid,{},
            rauc_install_journal::FallbackPolicy::supported,source);
        const auto state=reader.snapshot();
        const auto health_path=health_roots.find(scope.reservation_id);
        if(health_path!=health_roots.end()){
            need((!active||generation>boundary)&&state.latest&&state.latest_activation&&!state.staging&&!state.fallback_pending&&
                !state.latest_good,"retained rolling job conflicts with legacy health or retired lineage");
            const auto records=source->logical_records();
            for(const auto& [name,bytes]:records){
                if(health::role(name)!=health::Role::admission){continue;}
                const auto body=root_reader_source::json(bytes);
                const auto admitted=health::channel::decode_confirmation_response(body.at("admission").get<std::string>());
                need(admitted&&admitted->observation&&boot_effect_lab::hs(admitted->observation->binding.job)!=scope.job_id,
                    "retained rolling job has a legacy admission");
            }
            boot_effect_lab::Clock clock;
            const auto reading=boot_effect_lab::window(clock,work.stop);
            need((!work.admitted||work.admitted(work.admission_context))&&std::chrono::steady_clock::now()<work.deadline,
                "retained rolling head read expired");
            auto head=std::make_shared<const rauc_health_window::RetainedHead>(health_path->second,source->planned_install(),records,reading);
            const auto& frontier=head->frontier(reading);
            need((!work.admitted||work.admitted(work.admission_context))&&std::chrono::steady_clock::now()<work.deadline,
                "retained rolling head selection expired");
            if(retirement_history){
                retirement_history->rolling.emplace(frontier.payload().generation,head);
                collect(frontier.payload().witnesses);
            }
            retained=std::shared_ptr<Retained>(new Retained(directory,lease,uid,gid,frontier.payload().witnesses,
                !active||checkpoint_selected?checkpoint:nullptr,head));
            used_health_roots.insert(scope.reservation_id);
            previous=generation;
            continue;
        }
        need(state.latest_good&&state.latest_good->value.generation==generation&&!state.staging&&!state.fallback_pending,
             "retained generation has no completed last-good");
        if(active&&generation==boundary){predecessor_last_good=state.latest_good->bytes;}
        auto records=source->logical_records();
        collect(records);
        retained=std::shared_ptr<Retained>(new Retained(directory,lease,uid,gid,std::move(records),
            !active||checkpoint_selected?checkpoint:nullptr,retained?retained->health_:nullptr));
        previous=generation;
    }
    select_checkpoint();
    // After the rolling checkpoint commits, a signed successor policy may
    // still name retired roots. Only the committed reservation identities
    // permit omitting them from replay. They are never opened for writing.
    if (active && active->version == 3 && retirement) {
        for (const auto& retired : retirement->reservations) {
            if (health_roots.contains(retired.record_id)) {
                need(used_health_roots.insert(retired.record_id).second,
                    "retired rolling health root was part of the live suffix");
            }
        }
    }
    need(used_health_roots.size()==health_roots.size(),"unknown or retired rolling health reservation");
    if(retained){retained->retirement_history_=std::move(retirement_history);}
    return retained;
}
} // namespace sbk::edge::rauc_journal_slots

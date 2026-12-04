#pragma once

#include "rauc_reader_inventory.hpp"
#include "rauc_atomic_file.hpp"
#include <sbk_edge/update/root_job_records.hpp>
#include <memory>
#include <utility>

namespace sbk::edge::rauc_journal_slots {
namespace publication=rauc_record_publication;
namespace inventory=root_reader_inventory;
namespace record=boot_effect_record;
namespace install=rauc_install_record;
using boot_effect_lab::Fd;
using boot_effect_lab::need;

// Native LAB journal I/O adapter, not effect/boot/Parent authority. One serial
// coordinator, one store session, no CLI or capability declaration yet.
class Publisher final:public publication::Publisher {
    struct Anchor {Publisher* owner;};
    class DispatchSlot;
public:
    enum class Profile { immutable_records,dispatch_v2 };
    static constexpr std::size_t maximum_records=126,maximum_name=128;
    static constexpr std::size_t payload_capacity=2+maximum_name+install::max_record_bytes;
    static constexpr std::size_t completion_records=6;
    static update::RootJobRecordRequest request(update::RootJobRecordScope scope,std::size_t count=32,Profile profile=Profile::immutable_records){
        need(profile==Profile::immutable_records||profile==Profile::dispatch_v2,"journal slot profile");
        need(count>0&&count<=maximum_records-(profile==Profile::dispatch_v2?2U:0U),"journal slot count");
        update::RootJobRecordRequest out{std::move(scope),{{"journal-binding",4096}}};
        if(profile==Profile::dispatch_v2){out.records.push_back({std::string(marker_key),4096});out.records.push_back({std::string(receipt_key),4096});}
        for(std::size_t i=0;i<count;++i){out.records.push_back({key(i),payload_capacity});}
        return out;
    }
    Publisher(std::shared_ptr<update::RootJobRecordSession> session,int directory,int lease,
              install::Intent planned,bool initialize,unsigned uid=0,unsigned gid=0,Profile profile=Profile::immutable_records)
        :session_(std::move(session)),directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),
         lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),planned_(std::move(planned)),uid_(uid),gid_(gid),profile_(profile){
        need(session_&&session_->valid()&&install::valid(planned_),"journal slot session/installation");
        root_=root_reader_source::stat(directory_.get());lock_=root_reader_source::stat(lease_.get());check_owner(directory,lease,uid,gid);
        const auto& scope=session_->request().scope;
        need(scope.generation==planned_.generation&&scope.installation_operation==planned_.job&&
             scope.release_sha256==planned_.release_sha256&&scope.source_slot==install::slot_name(planned_.source)&&
             scope.target_slot==install::slot_name(planned_.target),"journal installation scope");
        need(session_->request().records.size()>generic_first(),"journal binding and pool required");
        const auto count=session_->request().records.size()-generic_first();
        need(session_->request()==request(scope,count,profile_),"journal exact slot profile");
        binding_=record::Json{{"format","sbk.edge.native-journal-slots"},{"version",logical_dispatch()?2:1},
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
    bool logical_dispatch() const noexcept override{return profile_==Profile::dispatch_v2;}
    std::unique_ptr<publication::DispatchResource> reserve_dispatch(const std::string&,bool,publication::Work={}) override;
    void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override{
        need(session_->valid()&&uid==uid_&&gid==gid_,"journal slot owner/session");
        const auto root=root_reader_source::stat(directory),lock=root_reader_source::stat(lease);struct stat named{};
        need(root_reader_source::same(root,root_)&&root_reader_source::same(lock,lock_)&&S_ISDIR(root.st_mode)&&
             root.st_uid==uid_&&root.st_gid==gid_&&(root.st_mode&07777)==0700&&
             !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&root_reader_source::same(lock,named)&&
             S_ISREG(lock.st_mode)&&lock.st_uid==uid_&&lock.st_gid==gid_&&(lock.st_mode&07777)==0600&&
             lock.st_nlink==1&&lock.st_size==0&&!::flock(lease,LOCK_EX|LOCK_NB),"journal slot root/lock changed");
    }
    publication::Records logical_records() const override{
        const auto rows=capture_bound();auto logical=decode(rows);auto all=physical();merge(all,logical);
        project_dispatch(logical,all,rows);
        (void)inventory::classify(all,{},inventory::FormatSet::fallback_install);return logical;
    }
    void check_completion_capacity() const override{
        const auto rows=capture_bound();std::size_t unused{};
        for(std::size_t i=generic_first();i<rows.records.size();++i){unused+=rows.records[i].state==update::RootJobRecordState::unused_bytes;}
        need(unused>=completion_records&&session_->check().ok(),"journal completion slots/extents unavailable");
        (void)logical_records();
    }
    bool publish(const std::string& target,const std::string& bytes,const publication::CanReplace& replace,const publication::Cut& cut) override{
        (void)replace;bounds(target,bytes);
        need(!logical_dispatch()||target!=activation_name(false),"mapped protocol2 terminal requires dedicated resource");
        const auto rows=capture_bound();auto logical=decode(rows);auto all=physical();merge(all,logical);
        project_dispatch(logical,all,rows);
        for(const auto& [name,value]:all){(void)value;need(!name.ends_with(".next"),"mapped journal requires staging cancellation");}
        const auto existing=all.find(target);
        if(existing!=all.end()){
            need(existing->second==bytes,"immutable mapped journal record");
            if(logical.contains(target)){
                for(std::size_t i=generic_first();i<rows.records.size();++i){
                    if(rows.records[i].state==update::RootJobRecordState::complete_bytes&&unpack(rows.records[i].payload).first==target){
                        need(session_->put(key(i-generic_first()),rows.records[i].payload).ok(),"mapped retry durability");break;
                    }
                }
            }else{rauc_atomic_file::synchronize(directory_.get(),target,bytes,uid_,gid_);}
            (void)logical_records();return false;
        }
        validate_scope(target,bytes);need(all.size()<rauc_install_journal::native_journal_entries,"mapped journal logical quota");
        all.emplace(target,bytes);(void)inventory::classify(all,{},inventory::FormatSet::fallback_install);
        std::size_t next=rows.records.size();
        for(std::size_t i=generic_first();i<rows.records.size();++i){if(rows.records[i].state==update::RootJobRecordState::unused_bytes){next=i;break;}}
        need(next<rows.records.size(),"mapped journal pool exhausted");
        std::string payload;payload.push_back(static_cast<char>(target.size()>>8));payload.push_back(static_cast<char>(target.size()&255));
        payload+=target;payload+=bytes;
        need(session_->put(key(next-generic_first()),payload).ok(),"mapped journal write/durability");
        (void)logical_records();
        // No create/rename occurs here. Do not report fictional cut points.
        if(cut){cut(publication::Step::directory_synced);}return true;
    }
private:
    static constexpr std::string_view marker_key="journal-dispatch-marker",receipt_key="journal-dispatch-receipt";
    static storage::FileOperation operation(const publication::Work& work){return {work.deadline,work.stop,work.admitted,work.admission_context};}
    std::size_t generic_first() const noexcept{return logical_dispatch()?3U:1U;}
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
    update::RootJobRecordSnapshot capture(publication::Work work={}) const{
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        auto rows=session_->capture(1024U*1024U,operation(work));need(rows.ok(),"journal slot capture failed");return rows;
    }
    update::RootJobRecordSnapshot capture_bound(publication::Work work={}) const{
        auto rows=capture(work);need(rows.records.front().state==update::RootJobRecordState::complete_bytes&&
             rows.records.front().payload==binding_,"journal slot binding changed");return rows;
    }
    publication::Records decode(const update::RootJobRecordSnapshot& rows) const{
        publication::Records out;
        for(std::size_t i=generic_first();i<rows.records.size();++i){
            if(rows.records[i].state==update::RootJobRecordState::unused_bytes){continue;}
            auto [name,bytes]=unpack(rows.records[i].payload);validate_scope(name,bytes);
            need(out.emplace(std::move(name),std::move(bytes)).second,"duplicate mapped logical record");
        }
        return out;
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
        auto logical=decode(rows);auto all=physical();merge(all,logical);project_dispatch(logical,all,rows);
        const auto found=all.find(activation_name(true));
        need(found!=all.end()&&found->second==expected,"dispatch immutable intent changed");
        const auto intent=rauc_activation_record::decode_intent(expected);need(intent&&intent->version==2,"dispatch intent protocol");
        (void)inventory::classify(all,{},inventory::FormatSet::fallback_install);return rows;
    }
    publication::Records physical() const{return inventory::capture_files(directory_.get(),lease_.get(),uid_,gid_);}
    static void merge(publication::Records& physical,const publication::Records& logical){
        for(const auto& [name,bytes]:logical){need(physical.emplace(name,bytes).second,"duplicate mapped/physical record");}
        need(physical.size()<=rauc_install_journal::native_journal_entries,"mapped native journal quota");
    }
    std::shared_ptr<update::RootJobRecordSession> session_;
    Fd directory_,lease_;
    const install::Intent planned_;
    const unsigned uid_,gid_;
    struct stat root_{},lock_{};
    const Profile profile_;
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
        void check(int directory,int lease,unsigned uid,unsigned gid,std::string_view expected,publication::Work work={}) const override{
            auto& parent=owner();parent.check_owner(directory,lease,uid,gid);need(intent_==expected,"dispatch resource foreign intent");
            refresh(parent.inspect_dispatch(intent_,work));
            need(marker_==parent.session_->inventory().records[2]&&receipt_==parent.session_->inventory().records[3],"dispatch original inventory changed");
        }
        bool publish_marker(const publication::Cut& cut,publication::Work work={}) const override{
            auto& parent=owner();const auto rows=parent.inspect_dispatch(intent_,work);refresh(rows);
            need(!consumed_,"dispatch terminal cannot grant again");
            const auto marker=rauc_activation_record::dispatch_pending(intent_);
            if(published_){need(parent.session_->put(marker_key,marker,operation(work)).ok(),"dispatch marker durability confirmation");return false;}
            need(parent.session_->check(operation(work)).ok(),"dispatch actual unused capacity");
            auto logical=parent.decode(rows);auto all=parent.physical();merge(all,logical);
            need(all.size()<rauc_install_journal::native_journal_entries&&all.emplace(parent.activation_name(false,true),marker).second,
                 "dispatch namespace capacity");
            (void)inventory::classify(all,{},inventory::FormatSet::fallback_install);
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
            need(parent.session_->put(receipt_key,bytes,operation(work)).ok(),"dispatch receipt write/durability");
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
    need(session_->check(operation(work)).ok(),"dispatch preinstalled capacity check");
    return std::make_unique<DispatchSlot>(*this,intent,rows);
}
} // namespace sbk::edge::rauc_journal_slots

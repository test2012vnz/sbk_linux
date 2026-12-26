#pragma once

#include "rauc_health_checkpoint_store.hpp"
#include "rauc_health_window_owner.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <tuple>

namespace sbk::edge::rauc_health_window {
namespace checkpoint=rauc_health_checkpoint;
namespace storage=rauc_health_checkpoint_store;
namespace journal=rauc_install_journal;
namespace install=rauc_install_record;
namespace record=boot_effect_record;
namespace inventory=root_reader_inventory;
namespace fixed=rauc_fixed_health_slots;
using boot_effect_lab::need;
using Records=rauc_record_publication::Records;
using Json=install::Json;
inline constexpr std::string_view format="sbk.edge.native-health-window";
inline constexpr std::size_t maximum_bytes=1024U*1024U,maximum_records=40,maximum_sessions=4;
struct Payload {
    std::uint64_t revision{};
    std::string previous_sha256,install_sha256,checkpoint,last_record;
    Records records;
};
inline std::string encode(const Payload& value){
    return Json{{"format",format},{"version",1},{"revision",value.revision},{"previous_sha256",value.previous_sha256},
        {"install_sha256",value.install_sha256},{"checkpoint",value.checkpoint},{"last_record",value.last_record},{"records",value.records}}.dump()+'\n';
}
inline std::array<std::string,6> installation_names(std::uint32_t generation){
    return {journal::Leaf{generation,journal::Kind::disarm_intent}.name(),journal::Leaf{generation,journal::Kind::disarm_receipt}.name(),
        journal::Leaf{generation,journal::Kind::intent}.name(),journal::Leaf{generation,journal::Kind::receipt}.name(),
        journal::Leaf{generation,journal::Kind::activation_intent}.name(),journal::Leaf{generation,journal::Kind::activation_receipt}.name()};
}
inline journal::State activated_state(const Records& files,const install::Intent& expected){
    const auto names=installation_names(expected.generation);
    const auto& raw=files.at(names[2]);const auto installed=install::decode_intent(raw);
    const auto receipt=install::decode_receipt(files.at(names[3]));
    const auto disabled=rauc_disarm_record::decode_intent(files.at(names[0]));
    const auto disabled_receipt=rauc_disarm_record::decode_receipt(files.at(names[1]));
    const auto active=rauc_activation_record::decode_intent(files.at(names[4]));
    const auto activated=rauc_activation_record::decode_receipt(files.at(names[5]));
    need(installed&&*installed==expected&&raw==install::encode_intent(expected)&&receipt&&
         receipt->outcome==install::Readback::installed&&!receipt->recovered&&install::matches(raw,*receipt)&&
         disabled&&disabled_receipt&&rauc_disarm_record::permits_install(files.at(names[0]),*disabled_receipt,expected,raw)&&
         active&&activated&&rauc_activation_record::bound(*active,raw,files.at(names[3]))&&
         activated->outcome==rauc_activation_record::Readback::activated&&rauc_activation_record::matches(files.at(names[4]),*activated),
         "health window activated installation evidence");
    journal::State out;
    out.latest=journal::Entry{raw,*installed,*receipt};
    out.latest_disarm=journal::DisarmEntry{files.at(names[0]),*disabled,*disabled_receipt};
    out.latest_activation=journal::ActivationEntry{files.at(names[4]),*active,*activated};
    out.entries=names.size();out.activation_present=true;out.activation_receipt_present=true;
    out.activation_min_version=out.activation_max_version=active->version;return out;
}
class Verified;
inline Verified verify(std::string_view,const checkpoint::Head&,const install::Intent&,const Verified* = nullptr);
class Verified final {
public:
    const Payload& payload() const noexcept{return payload_;}
    const std::string& sha256() const noexcept{return sha256_;}
    const Records& records() const noexcept{return records_;}
    const journal::State& state() const noexcept{return state_;}
    const journal::HealthCheckpointBoundary& boundary() const noexcept{return checkpoint_?checkpoint_->boundary():initial_;}
    const inventory::Snapshot& inventory() const noexcept{return inventory_;}
    const std::shared_ptr<const checkpoint::Verified>& anchor() const noexcept{return checkpoint_;}
private:
    friend Verified verify(std::string_view,const checkpoint::Head&,const install::Intent&,const Verified*);
    Verified(Payload payload,std::string sha256,Records records,std::shared_ptr<const checkpoint::Verified> selected,
            journal::State initial,Records initial_records,bool foreground_append)
        :payload_(std::move(payload)),sha256_(std::move(sha256)),records_(std::move(records)),checkpoint_(std::move(selected)),
         initial_(std::move(initial),std::move(initial_records),sha256_,payload_.revision) {
        auto files=records_;need(files.emplace("owner.lock","").second,"health window owner lock is external");
        const rauc_record_publication::HealthCheckpointView view{boundary()};
        inventory_=inventory::classify(files,{},inventory::FormatSet::fallback_install,{},view,foreground_append?&state_:nullptr);
        if(foreground_append){return;}
        journal::HistoryIndex index(journal::DisarmPolicy::required,journal::FallbackPolicy::supported);
        for(const auto& [name,bytes]:files){(void)bytes;if(!boundary().witnesses().contains(name)){index.add(name);}}
        state_=index.verify_after_health_checkpoint(boundary(),[&](const std::string& name)->const std::string&{return files.at(name);});
    }
    Payload payload_;
    std::string sha256_;
    Records records_;
    std::shared_ptr<const checkpoint::Verified> checkpoint_;
    journal::HealthCheckpointBoundary initial_;
    journal::State state_;
    inventory::Snapshot inventory_;
};
inline Verified verify(std::string_view bytes,const checkpoint::Head& head,const install::Intent& expected,const Verified* predecessor){
    need(!bytes.empty()&&bytes.size()<=maximum_bytes&&bytes.find('\0')==bytes.npos&&head.revision&&
         install::sha256(head.sha256)&&record::sha(bytes)==head.sha256,"health window pinned payload bounds");
    const auto wire=Json::parse(bytes,[](int depth,Json::parse_event_t,Json&){need(depth<=3,"health window payload depth");return true;});
    record::exact(wire,{"format","version","revision","previous_sha256","install_sha256","checkpoint","last_record","records"});
    need(wire.at("format")==format&&record::integer(wire.at("version"),1)==1&&wire.at("revision").is_number_unsigned()&&
         wire.at("records").is_object()&&wire.at("records").size()<=maximum_records&&wire.at("checkpoint").is_string()&&
         wire.at("checkpoint").get_ref<const std::string&>().size()<=checkpoint::maximum_bytes,"health window schema");
    for(const auto& [name,value]:wire.at("records").items()){
        need(name.size()<=128&&value.is_string()&&!value.get_ref<const std::string&>().empty()&&
             value.get_ref<const std::string&>().size()<=install::max_record_bytes,"health window record bounds");
    }
    Payload value{wire.at("revision").get<std::uint64_t>(),wire.at("previous_sha256").get<std::string>(),
        wire.at("install_sha256").get<std::string>(),wire.at("checkpoint").get<std::string>(),wire.at("last_record").get<std::string>(),wire.at("records").get<Records>()};
    need(value.revision==head.revision&&(value.revision==1?value.previous_sha256.empty():install::sha256(value.previous_sha256))&&
         install::valid(expected)&&value.install_sha256==record::sha(install::encode_intent(expected))&&encode(value)==bytes,
         "health window canonical installation scope");
    std::shared_ptr<const checkpoint::Verified> selected;
    Records all;
    if(predecessor){
        const auto& previous=predecessor->payload();
        need(previous.revision<UINT64_MAX&&value.revision==previous.revision+1U&&
             value.previous_sha256==predecessor->sha256()&&value.install_sha256==previous.install_sha256&&
             value.checkpoint==previous.checkpoint,"health window foreground checkpoint changed");
        selected=predecessor->anchor();
        need(static_cast<bool>(selected)==!value.checkpoint.empty(),"health window foreground checkpoint missing");
    }
    if(!value.checkpoint.empty()){
        if(!selected){
            const auto header=Json::parse(value.checkpoint,[](int depth,Json::parse_event_t,Json&){
                need(depth<=3,"health window embedded checkpoint depth");return true;
            });
            need(header.at("revision").is_number_unsigned(),"health window checkpoint revision");
            selected=std::make_shared<checkpoint::Verified>(checkpoint::verify(value.checkpoint,
                {header.at("revision").get<std::uint64_t>(),record::sha(value.checkpoint)},expected));
        }
        all=selected->payload().witnesses;
    }
    unsigned sessions{};
    const auto immutable=installation_names(expected.generation);
    for(const auto& [name,body]:value.records){
        need(all.emplace(name,body).second,"health window duplicate checkpoint record");
        if(const auto kind=fixed::role(name)){
            need(name.ends_with(".json"),"health window does not expose partial named stages");
            if(*kind==fixed::Role::admission){++sessions;}
        }else if(name.starts_with("fallback-")){
            const auto observation=rauc_fallback_record::decode(body);
            need(observation&&observation->generation==expected.generation,"health window fallback generation");
        }else{
            need(!selected&&std::ranges::find(immutable,name)!=immutable.end(),"health window closed role or installation");
        }
    }
    need(sessions<=maximum_sessions&&(value.last_record.empty()||value.records.contains(value.last_record)),"health window session bound or append marker");
    auto initial=activated_state(all,expected);Records initial_records;
    for(const auto& name:immutable){initial_records.emplace(name,all.at(name));}
    return Verified(std::move(value),head.sha256,std::move(all),std::move(selected),std::move(initial),std::move(initial_records),predecessor!=nullptr);
}
inline checkpoint::Payload compact_candidate(const Verified& current,const install::Intent& expected){
    need(current.inventory().install&&!current.inventory().install->pending&&!current.state().staging&&
         !current.state().fallback_pending&&current.state().latest_good,"health window cannot compact pending work");
    const auto& good=current.state().latest_good->value;
    need(current.payload().last_record==checkpoint::good_name(expected.generation,good.revision),
         "health window only compacts immediately after a completed fresh health");
    checkpoint::Payload out{current.anchor()?current.anchor()->payload().revision+1U:1U,expected.generation,good.revision,
        current.anchor()?current.anchor()->sha256():"",record::sha(install::encode_intent(expected)),
        record::sha(current.state().latest_good->bytes),{}};
    if(current.anchor()){need(current.anchor()->payload().revision<UINT64_MAX,"health window checkpoint revision exhausted");}
    const auto& files=current.records();
    for(const auto& name:installation_names(expected.generation)){out.witnesses.emplace(name,files.at(name));}
    const auto health=checkpoint::closed_health_records(files,good,current.state().latest_good->bytes,expected);
    out.witnesses.insert(health.begin(),health.end());
    const auto fallback=rauc_fallback_record::name(expected.generation,good.boot);
    if(files.contains(fallback)){out.witnesses.emplace(fallback,files.at(fallback));}
    const auto bytes=checkpoint::encode(out);const auto next=checkpoint::verify(bytes,{out.revision,record::sha(bytes)},expected);
    if(current.anchor()){checkpoint::verify_successor(*current.anchor(),next);}return out;
}
inline void verify_successor(const Verified& previous,const Verified& next){
    need(previous.payload().revision<UINT64_MAX&&next.payload().revision==previous.payload().revision+1U&&
         next.payload().previous_sha256==previous.sha256()&&next.payload().install_sha256==previous.payload().install_sha256,
         "health window predecessor CAS scope");
    if(next.payload().checkpoint==previous.payload().checkpoint){
        need(!next.payload().last_record.empty()&&next.payload().records.size()==previous.payload().records.size()+1U&&
             !previous.payload().records.contains(next.payload().last_record),"health window immutable append");
        for(const auto& [name,bytes]:previous.payload().records){
            need(next.payload().records.contains(name)&&next.payload().records.at(name)==bytes,"health window changed existing record");
        }
        return;
    }
    need(next.payload().records.empty()&&next.payload().last_record.empty()&&next.anchor(),"health window compaction clears only closed suffix");
    const auto expected=install::decode_intent(previous.state().latest->bytes);need(expected.has_value(),"health window installation decode");
    need(checkpoint::encode(compact_candidate(previous,*expected))==next.payload().checkpoint,"health window exact closed compaction");
}
struct Model {
    using Payload=rauc_health_window::Payload;
    using Verified=rauc_health_window::Verified;
    static constexpr auto maximum_bytes=rauc_health_window::maximum_bytes;
    static constexpr std::string_view bank_magic="SBKHWN01",head_magic="SBKHWHD1",binding_magic="SBKHWBD1";
    static auto encode(const Payload& value){return rauc_health_window::encode(value);}
    static auto verify(std::string_view bytes,const checkpoint::Head& head,const install::Intent& expected){return rauc_health_window::verify(bytes,head,expected);}
    static auto verify_append(std::string_view bytes,const checkpoint::Head& head,const install::Intent& expected,const Verified& previous){
        return rauc_health_window::verify(bytes,head,expected,&previous);
    }
    static void verify_successor(const Verified& previous,const Verified& next){rauc_health_window::verify_successor(previous,next);}
};
using Store=storage::BasicStore<Model>;

// Prove a closed predecessor under the retained store lock. A summary derived
// from a committed bank is valid only while that bank is still selected.
class RetainedHead final {
public:
    RetainedHead(const std::filesystem::path& root,const install::Intent& intent,const Records& activation,
                 const update::UpdateWindow& operation)
        :store_(root,intent,operation) {
        const auto selected=store_.selected(operation);
        need(selected&&selected->inventory().install&&!selected->inventory().install->pending&&
            selected->state().latest_good&&!selected->state().staging&&!selected->state().fallback_pending,
            "retained health window is not closed");
        for(const auto& name:installation_names(intent.generation)){
            need(activation.at(name)==selected->records().at(name),"retained health window activation mismatch");
        }
        if(selected->anchor()&&selected->payload().records.empty()){
            frontier_=selected->anchor();
        }else{
            const auto candidate=compact_candidate(*selected,intent);
            const auto bytes=checkpoint::encode(candidate);
            frontier_=std::make_shared<const checkpoint::Verified>(checkpoint::verify(bytes,{candidate.revision,record::sha(bytes)},intent));
        }
        need(frontier_->last_good_bytes()==selected->state().latest_good->bytes,"retained last-good differs from selected head");
        selected_sha_=selected->sha256();
    }
    const checkpoint::Verified& frontier(const update::UpdateWindow& operation) const {
        const auto selected=store_.selected(operation);
        need(selected&&selected->sha256()==selected_sha_,"retained rolling health head changed");
        return *frontier_;
    }
private:
    Store store_;
    std::shared_ptr<const checkpoint::Verified> frontier_;
    std::string selected_sha_;
};

class ForegroundTimings final {
public:
    explicit ForegroundTimings(const char* role) noexcept :role_(role) {}
    void mark(const char* phase) noexcept {
        if (count_ < samples_.size()) { samples_[count_++] = {phase, Clock::now()}; }
    }

    void emit() const noexcept {
        if (count_ == 0) { return; }
        const auto end = Clock::now();
        const auto failed = std::uncaught_exceptions() > exceptions_;
        for (std::size_t i = 0; i < count_; ++i) {
            const auto next = i + 1 < count_ ? samples_[i + 1].started : end;
            const auto duration = std::chrono::duration_cast<std::chrono::microseconds>(next - samples_[i].started);
            (void)std::fprintf(stderr, "rolling %s timing phase=%s duration_us=%lld unwind=%u\n",
                role_, samples_[i].phase, static_cast<long long>(duration.count()), unsigned(failed));
        }
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Sample { const char* phase; Clock::time_point started; };
    // A plan publishes with two full source checks, then the grant performs a third.
    std::array<Sample,96> samples_{};
    std::size_t count_{};
    int exceptions_ = std::uncaught_exceptions();
    const char* const role_;
};

// The actual Root install owner supplies the immutable activated evidence and
// keeps its native/readers/reset scope. This adapter owns storage, not effects.
class Publisher final:public rauc_record_publication::Publisher,public std::enable_shared_from_this<Publisher> {
public:
    using WriteCheck = std::function<void(const update::UpdateWindow&)>;
    enum class ForegroundUse { publish, settlement };
    using ForegroundCheck = std::function<void(const update::UpdateWindow&, ForegroundTimings*, ForegroundUse)>;
    class WriteScope final {
    public:
        ~WriteScope() {
            if (publisher_->settlement_ == this) { publisher_->settlement_ = nullptr; }
            publisher_->write_window_ = nullptr;
            publisher_->timings_ = nullptr;
            timings_.emit();
        }
        WriteScope(const WriteScope&)=delete;
        WriteScope& operator=(const WriteScope&)=delete;
    private:
        friend class Publisher;
        WriteScope(std::shared_ptr<Publisher> publisher,const update::UpdateWindow& operation, Records allowed={}, WriteCheck revalidate={})
            :publisher_(std::move(publisher)),operation_(operation),allowed_(std::move(allowed)),revalidate_(std::move(revalidate)),
             timings_(publisher_->measurement_role_) {
            publisher_->write_window_=&operation_;
            if (revalidate_) { publisher_->settlement_ = this; }
            else if (publisher_->measurement_role_) { publisher_->timings_ = &timings_; }
        }
        const std::shared_ptr<Publisher> publisher_;
        const update::UpdateWindow operation_;
        const Records allowed_;
        const WriteCheck revalidate_;
        ForegroundTimings timings_;
    };
    // Storage deadline only. The actor must independently verify its RAUC grant.
    std::unique_ptr<WriteScope> scope_write(const update::UpdateWindow& operation) {
        need((foreground_check_||writable_)&&!owner_&&!write_window_&&operation.live(),"invalid health window write scope");
        return std::unique_ptr<WriteScope>(new WriteScope(shared_from_this(),operation));
    }
    std::unique_ptr<WriteScope> scope_settlement(const update::UpdateWindow& operation,
            const boot_effect_lab::RollingNorReadback& observed, std::string_view prepared_intent, WriteCheck revalidate) {
        need(foreground_check_ && !owner_ && !write_window_ && operation.live() &&
            operation.deadline_ms - operation.issued.monotonic_ms <= 1000 && revalidate && record::hex(observed.operation,32),
            "invalid rolling health settlement scope");
        revalidate(operation);
        check_journal();
        if (!store_->usable_) {
            foreground_check_(operation, nullptr, ForegroundUse::settlement);
            store_->reopen_settlement(operation);
        }
        const auto current = store_->selected(operation);
        need(current != nullptr, "rolling health settlement has no committed head");
        const auto prefix = "healthy-" + observed.operation + '-';
        const auto& records = current->records();
        const auto plan_name = "health-plan-" + observed.operation + ".json";
        const auto intent = records.find(prefix + "intent.json"), plan = records.find(plan_name);
        need(intent != records.end() && plan != records.end() && intent->second == prepared_intent &&
            !records.contains(prefix + "outcome.json"), "rolling health settlement intent or plan changed");
        const auto decoded = rauc_health_plan_record::decode(plan->second);
        need(decoded && decoded->expected.generation == expected_.generation && decoded->expected.operation == observed.operation &&
            decoded->expected.boot == observed.boot && "rauc-healthy-" + std::string(install::slot_name(decoded->expected.running)) == observed.action &&
            decoded->before.sector_sha256 == observed.before_sha256 && decoded->expected.nor.sector_sha256 == observed.after_sha256 &&
            decoded->expected.health_intent_sha256 == record::sha(prepared_intent), "rolling health settlement readback binding");
        Records allowed{{prefix + "receipt.json", rauc_health_plan_record::expected_receipt(prepared_intent)},
            {checkpoint::good_name(decoded->expected.generation, decoded->expected.revision), rauc_last_good_record::encode(decoded->expected)}};
        need(operation.live(), "rolling health settlement window expired");
        return std::unique_ptr<WriteScope>(new WriteScope(shared_from_this(),operation,std::move(allowed),std::move(revalidate)));
    }
    void check_settled() const {
        need(settlement_, "rolling health settlement scope missing");
        check_write_access();
        (void)checked_snapshot();
    }
    enum class StorageOnlyLab {explicit_fixture};
    class ReleaseSourcePin final {
    public:
        ReleaseSourcePin(const ReleaseSourcePin&)=delete;
        ReleaseSourcePin& operator=(const ReleaseSourcePin&)=delete;
    private:
        friend class Publisher;
        ReleaseSourcePin(std::shared_ptr<const Publisher> owner,std::shared_ptr<const Verified> selected,
                const update::UpdateWindow& operation)
            :owner_(std::move(owner)),selected_(std::move(selected)),operation_(operation){}
        const std::shared_ptr<const Publisher> owner_;
        const std::shared_ptr<const Verified> selected_;
        const update::UpdateWindow operation_;
        mutable std::atomic_bool invalidated_{false};
    };
    // The verified immutable view includes replay, every logical record and the
    // checkpoint boundary. Store::selected still checks live file identities,
    // extents, head and active bank bytes against this same view on each call.
    std::unique_ptr<const ReleaseSourcePin> pin_release_source(const update::UpdateWindow& operation) const {
        need(!writable_&&!foreground_check_&&!owner_&&operation.live(),"release source requires read-only rolling publisher");
        check_journal();
        auto selected=store_->selected(operation);
        need(selected&&operation.live(),"release source needs a committed rolling head");
        return std::unique_ptr<const ReleaseSourcePin>(new ReleaseSourcePin(shared_from_this(),std::move(selected),operation));
    }
    void check_release_source(const ReleaseSourcePin& pin,const update::UpdateWindow& operation) const {
        const auto& original=pin.operation_;
        need(pin.owner_.get()==this&&!pin.invalidated_.load()&&!writable_&&!foreground_check_&&!owner_&&
            &operation.clock==&original.clock&&operation.issued.monotonic_ms>=original.issued.monotonic_ms&&
            operation.deadline_ms<=original.deadline_ms&&operation.suspend_ms<=original.suspend_ms&&
            original.live()&&operation.live(),"release source pin window changed");
        try {
            check_journal();
            need(store_->selected(operation)==pin.selected_&&original.live()&&operation.live(),"release source selected view changed");
        } catch (...) {
            pin.invalidated_.store(true);
            throw;
        }
    }
    Publisher(StorageOnlyLab,int directory,int lease,std::unique_ptr<Store> store,install::Intent expected,unsigned uid=0,unsigned gid=0)
        :Publisher(directory,lease,std::move(store),std::move(expected),uid,gid,{},true){}
    Publisher(std::shared_ptr<const rauc_health_window_owner::Lease> owner,int directory,int lease,std::unique_ptr<Store> store,
            install::Intent expected,unsigned uid=0,unsigned gid=0)
        :Publisher(directory,lease,std::move(store),std::move(expected),uid,gid,require_owner(std::move(owner)),true){}
    static std::shared_ptr<Publisher> open_read_only(int directory,int lease,std::unique_ptr<Store> store,
            install::Intent expected,const Records& activation,unsigned uid=0,unsigned gid=0) {
        auto view=std::shared_ptr<Publisher>(new Publisher(directory,lease,std::move(store),std::move(expected),uid,gid,{},false));
        const auto current=view->logical_records();
        for(const auto& name:installation_names(view->expected_.generation)){
            need(current.at(name)==activation.at(name),"health window differs from committed activation records");
        }
        return view;
    }
    void bind_fixture_foreground(StorageOnlyLab, WriteCheck staging, WriteCheck authorize, bool measure_fallback = false) {
        need(static_cast<bool>(authorize), "health window foreground fixture authorization");
        bind_foreground(std::move(staging), [authorize=std::move(authorize)](const auto& window, auto*, auto) { authorize(window); },
            measure_fallback ? "fallback" : nullptr);
    }
    // One serial read phase under the active foreground write scope. The
    // callback checks live reader/health/requester inputs against these facts.
    // Returning successfully does not create an effect permit.
    void check_prepared_grant(const update::UpdateWindow& original, std::string_view operation, std::string_view boot,
            install::Slot slot, std::string_view prepared_intent,
            const std::function<void(const inventory::Snapshot&)>& check_native) {
        mark_timing("grant_entry");
        need(!grant_reading_ && !settlement_ && foreground_check_ && write_window_ && original.live() && write_window_->live() &&
            &write_window_->clock == &original.clock && write_window_->issued == original.issued &&
            write_window_->deadline_ms == original.deadline_ms && write_window_->suspend_ms == original.suspend_ms &&
            record::hex(operation, 32) && check_native, "rolling health prepared grant window");
        struct ReadPhase {
            bool& active;
            ~ReadPhase() { active = false; }
        } phase{grant_reading_};
        grant_reading_ = true;
        mark_timing("grant_snapshot");
        check_journal();
        const auto frames = store_->pin_selected_frames(*write_window_);
        const auto& current = frames.verified;
        const auto head = store_->head();
        const auto& records = current->records();
        const auto prefix = "healthy-" + std::string(operation) + '-';
        check_health_capacity(*current, operation);
        mark_timing("grant_plan");
        const auto plan_name = "health-plan-" + std::string(operation) + ".json";
        const auto plan = records.find(plan_name);
        need(!prepared_intent.empty() && records.at(prefix + "intent.json") == prepared_intent &&
            current->payload().last_record == plan_name && plan != records.end(), "rolling health prepared plan missing or changed");
        const auto decoded = rauc_health_plan_record::decode(plan->second);
        need(decoded && decoded->expected.operation == operation && decoded->expected.boot == boot &&
            decoded->expected.running == slot && decoded->expected.generation == expected_.generation &&
            !records.contains(checkpoint::good_name(decoded->expected.generation, decoded->expected.revision)),
            "rolling health prepared plan binding");
        mark_timing("grant_native");
        check_native(current->inventory());
        mark_timing("grant_foreground");
        foreground_check_(*write_window_, timings_, ForegroundUse::publish);
        mark_timing("grant_journal");
        check_journal();
        mark_timing("grant_head");
        need(store_->head() == head, "rolling health prepared grant selected head changed");
        mark_timing("grant_storage");
        store_->check_selected_frames(frames,*write_window_);
        mark_timing("grant_deadline");
        need(original.live() && write_window_->live(), "rolling health prepared grant expired");
        mark_timing("grant_verified");
    }
    // Explicit handoff from this Root owner's immutable installation records.
    // Resources must already exist; no allocation, old-health migration or effect.
    static std::shared_ptr<Publisher> bootstrap_reserved(std::shared_ptr<const rauc_health_window_owner::Lease> owner,
            int directory,int lease,std::unique_ptr<Store> store,const install::Intent& expected,
            const rauc_record_publication::Publisher& source,unsigned uid=0,unsigned gid=0,
            const std::function<void(storage::CommitStep)>& cut={}) {
        need(store!=nullptr,"health window bootstrap store required");
        need(owner && !owner->bootstrap_only(), "health window bootstrap requires native two-stage authority");
        commit_initial(owner,directory,lease,*store,expected,source,owner->operation(),[&] { return owner; },uid,gid,cut);
        return std::make_shared<Publisher>(std::move(owner),directory,lease,std::move(store),expected,uid,gid);
    }
private:
    friend class sbk::edge::rauc_health_window_recovery::Actor;
    using BootstrapLease = std::shared_ptr<const rauc_health_window_owner::Lease>;
    using ExchangeAuthority = std::function<BootstrapLease()>;
    static void commit_initial(const std::shared_ptr<const rauc_health_window_owner::Lease>& owner,
            int directory,int lease,Store& store,const install::Intent& expected,
            const rauc_record_publication::Publisher& source,const update::UpdateWindow& startup,
            const ExchangeAuthority& exchange_authority,unsigned uid=0,unsigned gid=0,
            const std::function<void(storage::CommitStep)>& cut={}) {
        need(owner && owner->permits(expected) && owner->admitted() &&
            (!owner->bootstrap_only() || owner->preparation_only()) && startup.live(), "health window bootstrap Root scope");
        need(!store.head()&&!store.selected(owner->operation()),"health window bootstrap requires unbound reserved head");
        struct SourceSnapshot {
            Records files;
            std::optional<rauc_record_publication::CheckpointView> lineage;
            std::optional<rauc_record_publication::HealthCheckpointView> health;
        };
        const auto capture=[&](const BootstrapLease& scope) {
            const auto health=source.committed_health_checkpoint();
            need(source.logical_storage()&&!source.health_window_storage()&&
                 (!health||health->boundary.state().latest->intent.generation<expected.generation)&&
                 scope->owns_records(source.activation_records()),"health window bootstrap requires this Root record session");
            source.check_owner(directory,lease,uid,gid);
            auto files=inventory::capture_files(directory,lease,uid,gid);
            need(files.size()==1&&files.contains("owner.lock"),"health window bootstrap has unexpected physical journal records");
            for(const auto& [name,bytes]:source.logical_records()){
                need(files.emplace(name,bytes).second,"health window bootstrap duplicate record");
            }
            source.check_owner(directory,lease,uid,gid);
            return SourceSnapshot{std::move(files), source.committed_checkpoint(), health};
        };
        const auto identity = [](const SourceSnapshot& input) {
            using Lineage = std::tuple<std::string, std::uint32_t, unsigned>;
            using Health = std::pair<std::string, std::uint64_t>;
            return std::pair{
                input.lineage ? std::optional(Lineage{std::string(input.lineage->sha256), input.lineage->generation, input.lineage->version}) : std::nullopt,
                input.health ? std::optional(Health{input.health->boundary.sha256(), input.health->boundary.revision()}) : std::nullopt};
        };
        const auto source_before = capture(owner);
        const auto& [files, lineage, health] = source_before;
        const auto source_identity = identity(source_before);
        const auto facts = inventory::classify(files, {}, inventory::FormatSet::fallback_install, lineage, health);
        journal::HistoryIndex index(journal::DisarmPolicy::required, journal::FallbackPolicy::supported);
        for (const auto& [name, bytes] : files) {
            (void)bytes;
            if (!health || !health->boundary.witnesses().contains(name)) { index.add(name); }
        }
        const auto read = [&](const std::string& name) -> const std::string& { return files.at(name); };
        const auto history = health ? index.verify_after_health_checkpoint(health->boundary, read) :
            lineage ? index.verify_after_checkpoint(lineage->boundary, read) : index.verify(read);
        // The activated installation may be awaiting its first health. Its
        // journal cannot contain a current health session or recovery in flight.
        need(facts.install && !facts.install->staging && !facts.health_staging && !facts.last_good_staging &&
            !inventory::checkpoint_sessions_pending(files) && !history.staging && !history.fallback_pending && history.latest &&
            history.latest->intent == expected && (!history.latest_good || history.latest_good->value.generation < expected.generation),
            "health window bootstrap cannot discard pending or completed current health");
        for (const auto& [name, bytes] : files) {
            if (fixed::role(name) != fixed::Role::admission) { continue; }
            const auto body = root_reader_source::json(bytes);
            const auto admission = fixed::channel::decode_confirmation_response(body.at("admission").template get<std::string>());
            need(admission && admission->observation && boot_effect_lab::hs(admission->observation->binding.job) != expected.job,
                "health window bootstrap cannot discard current health admission");
        }
        (void)activated_state(files, expected);
        const auto payload = initial(files, expected);
        // Every cut remeasures the same source under its existing lease. Exact
        // bytes and immutable checkpoint identities bind the validation above.
        const auto recheck = [&](const BootstrapLease& scope) {
            const auto observed = capture(scope);
            need(observed.files == files && identity(observed) == source_identity,
                "health window bootstrap source changed during commit");
            scope->check();
        };
        const auto trace = [](const BootstrapLease& scope, std::string_view phase, bool ok) {
            if (!scope->bootstrap_only()) { return; }
            (void)std::fprintf(stderr, "health window bootstrap phase=%.*s ok=%u%s\n",
                static_cast<int>(phase.size()), phase.data(), unsigned(ok), scope->timing().c_str());
        };
        auto prepared = store.prepare_first_head(payload, owner->operation(), [&] { recheck(owner); }, [&](auto step) {
            trace(owner, step == storage::CommitStep::bank_synced ? "bank_synced" : "head_staged", true);
            if (cut) { cut(step); }
        });
        if (cut) { cut(storage::CommitStep::preparation_finished); }
        need(startup.live(), "health window startup expired after preparing head");
        const auto fresh = exchange_authority();
        need(fresh && fresh->permits(expected) && !fresh->preparation_only() &&
            owner->bootstrap_only() == fresh->bootstrap_only() && startup.live(), "health window bootstrap exchange scope");
        trace(fresh, "fresh_proof", true);
        (void)store.exchange_first_head(std::move(prepared), fresh->operation(), startup, [&] {
            try {
                if (cut) { cut(storage::CommitStep::before_first_exchange); }
                recheck(fresh);
                trace(fresh, "exchange_authorized", true);
            } catch (...) {
                trace(fresh, "exchange_authorized", false);
                throw;
            }
        }, [&](auto step) {
            trace(fresh, step == storage::CommitStep::head_exchanged ? "head_exchanged" : "directory_synced", true);
            if (cut) { cut(step); }
        });
    }
    void bind_foreground(WriteCheck staging, ForegroundCheck authorize, const char* measurement_role) {
        need(staging && authorize && !writable_ && !owner_ && !foreground_check_ && !write_window_, "health window foreground binding");
        staging_check_ = std::move(staging);
        foreground_check_ = std::move(authorize);
        measurement_role_ = measurement_role;
    }
    Publisher(int directory,int lease,std::unique_ptr<Store> store,install::Intent expected,unsigned uid,unsigned gid,
            std::shared_ptr<const rauc_health_window_owner::Lease> owner,bool writable)
        :directory_(::fcntl(directory,F_DUPFD_CLOEXEC,3)),lease_(::fcntl(lease,F_DUPFD_CLOEXEC,3)),store_(std::move(store)),
         expected_(std::move(expected)),uid_(uid),gid_(gid),owner_(std::move(owner)),writable_(writable){
        need(directory_.get()>=0&&lease_.get()>=0&&store_,"health window publisher descriptors");
        root_=root_reader_source::stat(directory_.get());lock_=root_reader_source::stat(lease_.get());
        check_owner(directory,lease,uid,gid);need(snapshot()!=nullptr,"health window publisher initialized snapshot");
    }
    static std::shared_ptr<const rauc_health_window_owner::Lease> require_owner(std::shared_ptr<const rauc_health_window_owner::Lease> owner){
        need(owner!=nullptr,"health window Root I/O owner required");return owner;
    }
    void check_scope() const {if(owner_){need(owner_->permits(expected_),"health window Root I/O installation mismatch");owner_->check();}}
    void mark_timing(const char* phase) const noexcept { if (timings_) { timings_->mark(phase); } }
    void check_write_access(ForegroundTimings* timings = nullptr) const {
        need(!grant_reading_ && ((writable_&&(!owner_||!owner_->bootstrap_only()))||(foreground_check_&&write_window_)),
            "health window view has no append or compaction authority");
        if(write_window_){need(write_window_->live(),"health window write window expired");}
        if(foreground_check_){foreground_check_(*write_window_, timings, settlement_ ? ForegroundUse::settlement : ForegroundUse::publish);}
        if(settlement_){settlement_->revalidate_(*write_window_);}
    }
    void check_journal() const {
        check_owner(directory_.get(),lease_.get(),uid_,gid_);
        check_physical_journal();
    }
    void check_physical_journal() const {
        auto physical=inventory::capture_files(directory_.get(),lease_.get(),uid_,gid_);
        need(physical.size()==1&&physical.contains("owner.lock"),"health window journal contains unexpected physical record");
    }
    std::shared_ptr<const Verified> checked_snapshot() const {
        check_journal();
        return snapshot();
    }
    static void check_health_capacity(const Verified& current, std::string_view operation) {
        const auto prefix="healthy-"+std::string(operation)+'-';
        need(record::hex(operation,32)&&current.records().contains(prefix+"intent.json")&&
             !current.records().contains(prefix+"receipt.json")&&!current.records().contains(prefix+"outcome.json")&&
             current.payload().records.size()<=maximum_records-3U,"health window completion scope");
    }
    void check_staging_access() const {
        need(staging_check_ && write_window_ && write_window_->live(), "health window staging scope expired");
        check_owner(directory_.get(), lease_.get(), uid_, gid_);
        staging_check_(*write_window_);
    }
public:
    bool logical_storage() const noexcept override{return true;}
    bool fixed_health_storage() const noexcept override{return true;}
    bool health_window_storage() const noexcept override{return true;}
    void check_owner(int directory,int lease,unsigned uid,unsigned gid) const override{
        check_scope();
        namespace fs=root_reader_source;const auto root=fs::stat(directory),lock=fs::stat(lease);struct stat named{};
        need(uid==uid_&&gid==gid_&&root.st_dev==root_.st_dev&&root.st_ino==root_.st_ino&&S_ISDIR(root.st_mode)&&
             root.st_uid==uid_&&root.st_gid==gid_&&(root.st_mode&07777)==0700&&fs::same(lock,lock_)&&
             !::fstatat(directory,"owner.lock",&named,AT_SYMLINK_NOFOLLOW)&&fs::same(lock,named)&&S_ISREG(lock.st_mode)&&
             lock.st_uid==uid_&&lock.st_gid==gid_&&lock.st_nlink==1&&lock.st_size==0&&(lock.st_mode&07777)==0600&&
             !::flock(lease,LOCK_EX|LOCK_NB),"health window publisher owner lease");
    }
    Records logical_records() const override{
        check_owner(directory_.get(),lease_.get(),uid_,gid_);auto current=snapshot();
        check_physical_journal();
        return current->records();
    }
    std::optional<rauc_record_publication::HealthCheckpointView> committed_health_checkpoint() const override{
        check_owner(directory_.get(),lease_.get(),uid_,gid_);const auto current=snapshot();
        return rauc_record_publication::HealthCheckpointView{current->boundary()};
    }
    void check_completion_capacity() const override{check_write_access();(void)logical_records();}
    void check_health_completion_capacity(std::string_view operation) const override{
        if (foreground_check_) {
            check_health_capacity(*checked_snapshot(), operation);
            check_write_access();
        } else {
            check_health_capacity(*snapshot(), operation);
            check_completion_capacity();
        }
    }
    bool publish(const std::string& name,const std::string& bytes,const rauc_record_publication::CanReplace&,
            const rauc_record_publication::Cut& cut) override{
        return publish_record(name,bytes,cut);
    }
    bool publish_health_plan(std::string_view operation,const std::string& name,const std::string& bytes,
            const rauc_record_publication::CanReplace& replace,const rauc_record_publication::Cut& cut) override{
        if (!foreground_check_ || settlement_) {
            return rauc_record_publication::Publisher::publish_health_plan(operation,name,bytes,replace,cut);
        }
        need(record::hex(operation,32) && name=="health-plan-"+std::string(operation)+".json",
            "rolling health plan capacity scope");
        return publish_record(name,bytes,cut,operation);
    }
private:
    bool publish_record(const std::string& name,const std::string& bytes,const rauc_record_publication::Cut& cut,
            std::optional<std::string_view> plan_capacity={}) {
        if (settlement_) {
            const auto allowed = settlement_->allowed_.find(name);
            need(allowed != settlement_->allowed_.end() && allowed->second == bytes, "rolling health settlement publication outside receipt or last-good");
        }
        auto* plan_timings = plan_capacity ? timings_ : nullptr;
        if (plan_timings) { plan_timings->mark("plan_source"); }
        check_write_access(plan_timings);
        if (plan_timings) { plan_timings->mark("plan_snapshot"); }
        const auto legacy_records = foreground_check_ ? Records{} : logical_records();
        const auto current = foreground_check_ ? checked_snapshot() : snapshot();
        if(plan_capacity){check_health_capacity(*current,*plan_capacity);}
        const auto& all = foreground_check_ ? current->records() : legacy_records;
        if(const auto found=all.find(name);found!=all.end()){
            need(found->second==bytes,"health window existing record immutable");
            (void)store_->publish(store_->head(),current->payload(),write_window());check_write_access();check_scope();return false;
        }
        need(fixed::role(name).has_value()||name.starts_with("fallback-"),"health window health-only publication");
        auto next=current->payload();need(next.revision<UINT64_MAX,"health window revision exhausted");
        ++next.revision;next.previous_sha256=current->sha256();next.last_record=name;
        need(next.records.emplace(name,bytes).second,"health window duplicate append");
        if (plan_timings) { plan_timings->mark("plan_stage"); }
        if (staging_check_) {
            const auto started = std::chrono::steady_clock::now();
            const auto role = fixed::role(name);
            const bool foreground_append = !settlement_ && role && (*role==fixed::Role::intent||*role==fixed::Role::plan);
            const auto trace = [&](std::string_view phase) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started);
                (void)std::fprintf(stderr, "rolling health phase=%.*s role=%d elapsed_us=%lld window_open=%u\n",
                    static_cast<int>(phase.size()), phase.data(), role ? static_cast<int>(*role) : -1,
                    static_cast<long long>(elapsed.count()), unsigned(write_window_->live()));
            };
            (void)store_->publish_guarded(store_->head(), next, write_window(), [&](storage::CommitStep step) {
                if (plan_timings) {
                    constexpr std::array cuts{"plan_bank_synced", "plan_head_staged", "plan_head_exchanged", "plan_directory_synced"};
                    plan_timings->mark(cuts.at(static_cast<std::size_t>(step)));
                }
                check_staging_access();
                constexpr std::array<std::string_view, 4> phases{"bank_synced", "head_staged", "head_exchanged", "directory_synced"};
                if (!plan_timings) { trace(phases.at(static_cast<std::size_t>(step))); }
            }, [&] {
                if (plan_timings) { plan_timings->mark("plan_exchange_source"); }
                check_write_access(plan_timings);
                if (plan_timings) { plan_timings->mark("plan_exchange_authorized"); }
                if (!plan_timings) { trace("exchange_authorized"); }
            }, settlement_ != nullptr, plan_timings ? std::function<void(const char*)>([plan_timings](const char* phase) {
                plan_timings->mark(phase);
            }) : std::function<void(const char*)>{}, foreground_append ? current.get() : nullptr);
        } else {
            (void)store_->publish(store_->head(),next,write_window(),[this](storage::CommitStep){check_write_access();check_scope();});
            check_write_access();check_scope();
        }
        if(cut){cut(rauc_record_publication::Step::directory_synced);}
        if (plan_timings) { plan_timings->mark("plan_published"); }
        return true;
    }
public:
    storage::CommitResult compact(const update::UpdateWindow& operation,const std::function<void(storage::CommitStep)>& cut={}){
        need(!settlement_, "rolling health settlement cannot compact");
        check_write_access();
        (void)logical_records();need(operation.live(),"health window compaction caller expired");
        const auto allowed=write_window_?write_window():owner_?owner_->operation():operation;
        const auto current=store_->selected(allowed);auto next=current->payload();
        if(current->anchor()&&next.records.empty()){const auto result=store_->publish(store_->head(),next,allowed);check_scope();return result;}
        need(next.revision<UINT64_MAX,"health window revision exhausted");++next.revision;next.previous_sha256=current->sha256();
        next.checkpoint=checkpoint::encode(compact_candidate(*current,expected_));next.records.clear();next.last_record.clear();
        const auto result=store_->publish(store_->head(),next,allowed,[&](storage::CommitStep phase){
            check_write_access();check_scope();if(cut){cut(phase);check_write_access();check_scope();}
        });check_scope();return result;
    }
    bool compact_completed(const update::UpdateWindow& operation) {
        const auto current=snapshot();
        if(!current->state().latest_good||current->inventory().install->pending||current->state().staging||current->state().fallback_pending||
            current->payload().last_record!=checkpoint::good_name(expected_.generation,current->state().latest_good->value.revision)){return false;}
        return compact(operation).changed;
    }
    static Payload initial(const Records& activated,const install::Intent& expected){
        Records exact;for(const auto& name:installation_names(expected.generation)){exact.emplace(name,activated.at(name));}
        Payload out{1,"",record::sha(install::encode_intent(expected)),"","",std::move(exact)};
        const auto bytes=encode(out);(void)verify(bytes,{1,record::sha(bytes)},expected);return out;
    }
private:
    update::UpdateWindow window() const{check_scope();return owner_?owner_->operation():boot_effect_lab::wide_window(clock_);}
    update::UpdateWindow write_window() const {
        return write_window_?*write_window_:window();
    }
    std::shared_ptr<const Verified> snapshot() const{
        const auto current=store_->selected(write_window());need(current!=nullptr,"health window no committed initialization");return current;
    }
    boot_effect_lab::Fd directory_,lease_;
    const std::unique_ptr<Store> store_;
    const install::Intent expected_;
    const unsigned uid_,gid_;
    const std::shared_ptr<const rauc_health_window_owner::Lease> owner_;
    const bool writable_;
    struct stat root_{},lock_{};
    mutable boot_effect_lab::Clock clock_;
    WriteCheck staging_check_;
    ForegroundCheck foreground_check_;
    const char* measurement_role_{};
    ForegroundTimings* timings_{};
    const update::UpdateWindow* write_window_{};
    const WriteScope* settlement_{};
    bool grant_reading_{};
};
} // namespace sbk::edge::rauc_health_window

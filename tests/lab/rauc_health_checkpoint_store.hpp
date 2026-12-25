#pragma once

#include "rauc_health_checkpoint.hpp"
#include <sbk_edge/platform/linux/durable_files.hpp>

namespace sbk::edge::rauc_health_window {class Publisher;}
namespace sbk::edge::rauc_health_checkpoint_store {
namespace checkpoint=rauc_health_checkpoint;
namespace record=boot_effect_record;
namespace native=platform::linux;
using boot_effect_lab::need;
using Json=rauc_install_record::Json;

inline constexpr std::array<std::string_view,2> banks{"bank-a.bin","bank-b.bin"};
inline constexpr std::string_view active="head.bin",stage="head-stage.bin",binding="binding.bin";
inline constexpr std::size_t frame_header_bytes=80,bank_bytes=checkpoint::maximum_bytes+frame_header_bytes,small_bytes=4096;
inline constexpr std::string_view bank_magic="SBKHBN01",head_magic="SBKHHD01",binding_magic="SBKHBD01";
struct Head {
    unsigned bank{};
    std::uint64_t revision{};
    std::string sha256;
    bool operator==(const Head&) const=default;
};
enum class CommitStep {bank_synced,head_staged,head_exchanged,directory_synced,preparation_finished,before_first_exchange};
struct CommitResult {Head head;bool changed{};};
inline std::string encode_head(const Head& value){
    need(value.bank<2&&value.revision&&rauc_install_record::sha256(value.sha256),"health storage head fields");
    return Json{{"format","sbk.edge.qemu.health-checkpoint-head"},{"version",1},{"bank",value.bank},
        {"revision",value.revision},{"sha256",value.sha256}}.dump()+'\n';
}
inline Head decode_head(std::string_view bytes){
    const auto value=root_reader_source::json(bytes);
    record::exact(value,{"format","version","bank","revision","sha256"});
    need(value.at("format")=="sbk.edge.qemu.health-checkpoint-head"&&record::integer(value.at("version"),1)==1&&
         value.at("revision").is_number_unsigned(),"health storage head schema");
    Head out{static_cast<unsigned>(record::integer(value.at("bank"),1)),value.at("revision").get<std::uint64_t>(),value.at("sha256").get<std::string>()};
    need(encode_head(out)==bytes,"health storage head canonical encoding");return out;
}
inline bool zero(std::string_view bytes){return std::ranges::all_of(bytes,[](char byte){return byte=='\0';});}
inline std::string frame(std::string_view magic,std::string_view body,std::size_t capacity){
    need(magic.size()==8&&!body.empty()&&capacity>=frame_header_bytes&&body.size()<=capacity-frame_header_bytes&&
         body.find('\0')==body.npos,"health storage frame bounds");
    std::string out(capacity,'\0');out.replace(0,8,magic);
    auto length=static_cast<std::uint64_t>(body.size());
    for(std::size_t i=0;i<8;++i){out[8+i]=static_cast<char>(length&255U);length>>=8U;}
    out.replace(16,64,record::sha(body));out.replace(frame_header_bytes,body.size(),body);return out;
}
inline std::optional<std::string> unframe(std::string_view bytes,std::string_view magic,std::size_t capacity){
    need(bytes.size()==capacity&&capacity>=frame_header_bytes,"health storage frame capacity");
    if(zero(bytes)){return {};}
    need(bytes.substr(0,8)==magic,"health storage frame magic");
    std::uint64_t length{};
    for(std::size_t i=0;i<8;++i){length|=static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[8+i]))<<(i*8U);}
    need(length&&length<=capacity-frame_header_bytes,"health storage frame length");
    const auto body=bytes.substr(frame_header_bytes,static_cast<std::size_t>(length));
    need(body.find('\0')==body.npos&&record::sha(body)==bytes.substr(16,64)&&zero(bytes.substr(frame_header_bytes+body.size())),
         "health storage frame digest or padding");
    return std::string(body);
}
inline Json node_json(platform::FileNodeId node){return Json{{"device",node.device},{"inode",node.inode}};}
inline platform::FileNodeId node(const Json& value){
    record::exact(value,{"device","inode"});
    need(value.at("device").is_number_unsigned()&&value.at("inode").is_number_unsigned(),"health storage node type");
    const platform::FileNodeId out{value.at("device").get<std::uint64_t>(),value.at("inode").get<std::uint64_t>()};
    need(out.inode!=0,"health storage node identity");return out;
}
inline std::size_t capacity(std::string_view name){
    if(std::ranges::find(banks,name)!=banks.end()){return bank_bytes;}
    need(name==active||name==stage||name==binding,"health storage closed resource name");return small_bytes;
}
inline platform::FileWork work(const update::UpdateWindow& window){
    return {[](const void* context) noexcept{return static_cast<const update::UpdateWindow*>(context)->live();},&window};
}

// Storage only. The Root owner separately holds the journal/native/reset/reader
// proofs. A zero head is an unbound checkpoint, never absence of an effect.
struct CheckpointModel {
    using Payload=checkpoint::Payload;
    using Verified=checkpoint::Verified;
    static constexpr auto maximum_bytes=checkpoint::maximum_bytes;
    static constexpr auto bank_magic=rauc_health_checkpoint_store::bank_magic;
    static constexpr auto head_magic=rauc_health_checkpoint_store::head_magic;
    static constexpr auto binding_magic=rauc_health_checkpoint_store::binding_magic;
    static auto encode(const Payload& value){return checkpoint::encode(value);}
    static auto verify(std::string_view bytes,const checkpoint::Head& head,const rauc_install_record::Intent& expected){
        return checkpoint::verify(bytes,head,expected);
    }
    static void verify_successor(const Verified& previous,const Verified& next){checkpoint::verify_successor(previous,next);}
};
template<class Model> class BasicStore final {
public:
    using Payload=typename Model::Payload;
    using Verified=typename Model::Verified;
    static constexpr auto bank_bytes=Model::maximum_bytes+frame_header_bytes;
    static constexpr auto bank_magic=Model::bank_magic,head_magic=Model::head_magic,binding_magic=Model::binding_magic;
    static std::size_t capacity(std::string_view name){
        return std::ranges::find(banks,name)!=banks.end()?bank_bytes:rauc_health_checkpoint_store::capacity(name);
    }
    enum class Reservation { fresh, allow_virgin_retry };
    static std::unique_ptr<BasicStore> create(const std::filesystem::path& root,const rauc_install_record::Intent& expected,
            const update::UpdateWindow& window,std::shared_ptr<native::LinuxFileIo> io={},Reservation reservation=Reservation::fresh){
        need(window.live()&&rauc_install_record::valid(expected),"health storage create scope");
        auto opened=native::open_existing_durable_files(root,io);need(opened.files!=nullptr,"health storage provisioned root");
        auto& files=*opened.files;
        const auto initial=files.list("",6);
        if(reservation==Reservation::allow_virgin_retry&&initial.ok()&&initial.entries.size()==6){
            opened.files.reset();
            auto existing=std::make_unique<BasicStore>(root,expected,window,std::move(io));
            existing->check_virgin(window);
            return existing;
        }
        need(initial.ok()&&initial.entries.size()==1&&initial.entries.front().name=="owner.lock","health storage create requires empty owned root");
        const auto root_id=files.root_identity();need(root_id.ok(),"health storage root identity");
        std::vector<platform::FileAllocation> wanted;
        for(const auto name:{banks[0],banks[1],active,stage,binding}){wanted.push_back({std::string(name),capacity(name)});}
        auto reserved=files.reserve_new_files(wanted,0,work(window));need(reserved.ok()&&reserved.files,"health storage reserve original files");
        const std::array<char,platform::reserved_chunk_bytes> zeros{};
        for(const auto& file:wanted){
            for(auto left=file.bytes;left;){
                const auto count=static_cast<std::size_t>(std::min<std::uint64_t>(left,zeros.size()));
                need(reserved.files->append(file.path,std::span(zeros).first(count),work(window)).ok(),"health storage initialize extents");left-=count;
            }
        }
        need(reserved.files->finish(work(window)).ok()&&files.sync_directory("").ok(),"health storage reserve sync");
        reserved.files.reset();
        const auto listing=files.list("",6);need(listing.ok()&&listing.entries.size()==6,"health storage original inventory");
        Json rows=Json::array();platform::FileEntry binding_entry;
        for(const auto& file:listing.entries){
            if(file.name=="owner.lock"){continue;}
            need(!file.directory&&file.bytes==capacity(file.name),"health storage reserved size");
            rows.push_back({{"name",file.name},{"bytes",file.bytes},{"identity",node_json(file.identity)}});
            if(file.name==binding){binding_entry=file;}
        }
        std::sort(rows.begin(),rows.end(),[](const Json& left,const Json& right){return left.at("name")<right.at("name");});
        const auto body=Json{{"format","sbk.edge.native-health-storage"},{"version",1},{"root",node_json(root_id.identity)},
            {"owner_lock",node_json(initial.entries.front().identity)},{"install_sha256",record::sha(rauc_install_record::encode_intent(expected))},
            {"resources",rows}}.dump()+'\n';
        need(files.write_allocated_file(binding_entry,frame(binding_magic,body,small_bytes),work(window)).ok()&&
             files.sync_directory("").ok(),"health storage binding commit");
        opened.files.reset();return std::make_unique<BasicStore>(root,expected,window,std::move(io));
    }

    BasicStore(const std::filesystem::path& root,rauc_install_record::Intent expected,const update::UpdateWindow& window,
            std::shared_ptr<native::LinuxFileIo> io={}) :expected_(std::move(expected)) {
        auto opened=native::open_existing_durable_files(root,std::move(io));need(window.live()&&opened.files,"health storage existing root");
        files_=std::move(opened.files);
        const auto raw=files_->read(binding,small_bytes);need(raw.ok(),"health storage binding unreadable");
        const auto body=unframe(raw.bytes,binding_magic,small_bytes);need(body.has_value(),"health storage incomplete binding");
        binding_frame_=raw.bytes;
        const auto value=root_reader_source::json(*body);
        record::exact(value,{"format","version","root","owner_lock","install_sha256","resources"});
        need(value.at("format")=="sbk.edge.native-health-storage"&&record::integer(value.at("version"),1)==1&&
             value.at("install_sha256")==record::sha(rauc_install_record::encode_intent(expected_))&&
             value.at("resources").is_array()&&value.at("resources").size()==5&&value.dump()+'\n'==*body,"health storage binding scope");
        root_=node(value.at("root"));lock_=node(value.at("owner_lock"));
        for(const auto& row:value.at("resources")){
            record::exact(row,{"name","bytes","identity"});const auto name=row.at("name").template get<std::string>();
            need(row.at("bytes").is_number_unsigned()&&row.at("bytes").template get<std::uint64_t>()==capacity(name)&&
                 originals_.emplace(name,platform::FileEntry{name,false,capacity(name),node(row.at("identity"))}).second,"health storage resource binding");
        }
        for(const auto name:{banks[0],banks[1],active,stage,binding}){need(originals_.contains(std::string(name)),"health storage missing original role");}
        (void)resources(window);load(window);check(window);
    }

    const std::optional<Head>& head() const noexcept{return head_;}
    std::shared_ptr<const Verified> selected(const update::UpdateWindow& window) const{check(window);return selected_;}
    std::vector<platform::FileEntry> inventory(const update::UpdateWindow& window) const{check(window);return resources(window);}
    void check_virgin(const update::UpdateWindow& window) const {
        check(window);
        need(!head_,"health storage already has a committed head");
        for(const auto name:{banks[0],banks[1],stage}) {
            const auto bytes=files_->read(name,capacity(name));
            need(bytes.ok()&&bytes.bytes.size()==capacity(name)&&zero(bytes.bytes),"health storage has unselected write evidence");
        }
        need(window.live()&&files_->check_root().ok(),"health storage virgin check expired");
    }
    void check(const update::UpdateWindow& window) const { check_selected(window); }

    CommitResult publish(const std::optional<Head>& expected,const Payload& payload,const update::UpdateWindow& window,
            const std::function<void(CommitStep)>& cut={}){
        return publish_guarded(expected, payload, window, cut, {});
    }

private:
    friend class sbk::edge::rauc_health_window::Publisher;

    // Local to the publisher's guarded read phase. Frames come from the same
    // reads that verify the selected state, including their complete padding.
    struct SelectedFrames {
        std::shared_ptr<const Verified> verified;
        std::string head, bank;
    };
    void check_selected(const update::UpdateWindow& window, SelectedFrames* frames = nullptr) const {
        need(usable_&&window.live(),"health storage closed or expired handle");
        (void)resources(window);
        auto actual_head=read_raw_frame(active,small_bytes);
        const auto body=unframe(actual_head,head_magic,small_bytes);
        const auto selected=body?std::optional(decode_head(*body)):std::nullopt;
        need(selected==head_,"health storage active head changed");
        if(head_){
            auto actual_bank=read_raw_frame(banks.at(head_->bank),bank_bytes);
            const auto payload=unframe(actual_bank,bank_magic,bank_bytes);
            need(payload&&std::string_view(actual_bank).substr(16,64)==head_->sha256&&selected_&&selected_->sha256()==head_->sha256,
                 "health storage active payload changed");
            if(frames){*frames={selected_,std::move(actual_head),std::move(actual_bank)};}
        }
        need(window.live()&&files_->check_root().ok(),"health storage check expired");
    }
    SelectedFrames pin_selected_frames(const update::UpdateWindow& window) const {
        SelectedFrames frames;
        check_selected(window,&frames);
        need(frames.verified!=nullptr,"health storage grant has no selected frames");
        return frames;
    }
    void check_selected_frames(const SelectedFrames& frames,const update::UpdateWindow& window) const {
        need(usable_&&window.live()&&head_&&selected_==frames.verified,"health storage grant selection changed or expired");
        (void)resources(window);
        need(read_raw_frame(active,small_bytes)==frames.head,"health storage grant head changed");
        need(read_raw_frame(banks.at(head_->bank),bank_bytes)==frames.bank,"health storage grant bank changed");
        need(window.live()&&files_->check_root().ok(),"health storage grant check expired");
    }

    CommitResult publish_guarded(const std::optional<Head>& expected,const Payload& payload,const update::UpdateWindow& window,
            const std::function<void(CommitStep)>& cut, const std::function<void()>& authorize_exchange, bool settlement = false,
            const std::function<void(const char*)>& timing = {}, const Verified* append_predecessor = nullptr) {
        need(!first_head_prepared_, "first head already prepared on this store");
        if (timing) { timing("plan_predecessor"); }
        check(window);
        if (timing) { timing("plan_encode_verify"); }
        const auto bytes=Model::encode(payload);
        const checkpoint::Head candidate{payload.revision,record::sha(bytes)};
        auto verified=std::make_shared<Verified>([&] {
            if constexpr (requires { Model::verify_append(bytes,candidate,expected_,*append_predecessor); }) {
                if(append_predecessor){
                    need(head_==expected&&selected_.get()==append_predecessor,"health storage foreground predecessor changed");
                    return Model::verify_append(bytes,candidate,expected_,*append_predecessor);
                }
            }
            return Model::verify(bytes,candidate,expected_);
        }());
        if(head_&&head_->sha256==verified->sha256()){
            const bool retry=expected?expected->revision<UINT64_MAX&&expected->bank==1U-head_->bank&&expected->revision+1U==head_->revision&&
                expected->sha256==payload.previous_sha256:payload.revision==1&&head_->bank==0;
            need(head_==expected||retry,"health storage retry predecessor");
            need(files_->sync_directory("").ok(),"health storage retry directory sync");check(window);return {*head_,false};
        }
        need(head_==expected,"health storage compare-and-swap");
        if(head_){Model::verify_successor(*selected_,*verified);}
        else{need(payload.revision==1,"health storage first checkpoint revision");}
        const Head next{head_?1U-head_->bank:0U,payload.revision,verified->sha256()};
        if (timing) { timing("plan_resources"); }
        auto entries=resources(window);
        const auto find=[&](std::string_view name)->platform::FileEntry{
            const auto found=std::ranges::find(entries,name,&platform::FileEntry::name);need(found!=entries.end(),"health storage reserved role");return *found;
        };
        struct Failure {bool& usable;bool complete{};~Failure(){if(!complete){usable=false;}}} failure{usable_};
        const auto bank=find(banks.at(next.bank)),staged=find(stage),old_head=find(active);
        if (settlement) {
            need(head_ && authorize_exchange, "health storage settlement requires pinned predecessor");
            settlement_cut_ = SettlementCut{*head_, next};
        }
        if (timing) { timing("plan_bank_write_sync"); }
        need(files_->write_allocated_file(bank,frame(bank_magic,bytes,bank_bytes),work(window)).ok(),"health storage bank write/sync");
        if (timing) { timing("plan_bank_readback"); }
        need(read_frame(bank.name,bank_magic,bank_bytes)==bytes,"health storage bank readback");
        if(cut){cut(CommitStep::bank_synced);}
        if (authorize_exchange) {
            need(window.live() && files_->check_root().ok() && read_head(active) == expected,
                "rolling health predecessor changed before staged head");
        }
        const auto head_body=encode_head(next);
        need(files_->write_allocated_file(staged,frame(head_magic,head_body,small_bytes),work(window)).ok()&&
             read_frame(stage,head_magic,small_bytes)==head_body,"health storage staged head write/sync");
        if(cut){cut(CommitStep::head_staged);}
        if (authorize_exchange) {
            authorize_exchange();
            const auto names = resources(window);
            need(entry(names, bank.name) == bank && entry(names, stage) == staged && entry(names, active) == old_head &&
                read_frame(bank.name, bank_magic, bank_bytes) == bytes && read_frame(stage, head_magic, small_bytes) == head_body,
                "rolling health prepared record or head changed before exchange");
        }
        check(window);
        try {
            need(files_->exchange_allocated_files(old_head,staged,work(window)).ok(),"health storage atomic head exchange");
            if(cut){cut(CommitStep::head_exchanged);}
            need(files_->sync_directory("").ok(),"health storage head directory sync");
            if(cut){cut(CommitStep::directory_synced);}
            need(read_head(active)==next,"health storage exchanged head readback");
            head_=next;selected_=std::move(verified);check(window);settlement_cut_.reset();failure.complete=true;return {next,true};
        } catch (const std::exception& error) {
            if (!authorize_exchange) { throw; }
            throw std::runtime_error("rolling health publication indeterminate: " + std::string(error.what()));
        } catch (...) {
            if (!authorize_exchange) { throw; }
            throw std::runtime_error("rolling health publication indeterminate after exchange attempt");
        }
    }

    struct SettlementCut { Head predecessor, candidate; };

    void reopen_settlement(const update::UpdateWindow& window) {
        if (usable_) { return; }
        need(settlement_cut_.has_value() && !first_head_prepared_, "health storage closed outside settlement");
        (void)resources(window);
        const auto current = read_head(active);
        need(current && (*current == settlement_cut_->predecessor || *current == settlement_cut_->candidate),
            "health storage settlement foreign active head");
        const auto name = banks.at(current->bank);
        const auto body = read_frame(name, bank_magic, bank_bytes);
        need(body.has_value(), "health storage settlement selected bank empty");
        auto recovered = std::make_shared<Verified>(Model::verify(*body,{current->revision,current->sha256},expected_));
        need(window.live() && files_->sync_directory("").ok(), "health storage settlement reopen directory sync");
        (void)resources(window);
        need(read_head(active) == current && read_frame(name, bank_magic, bank_bytes) == body && window.live(),
            "health storage settlement selected bytes changed during reopen");
        head_ = *current;
        selected_ = std::move(recovered);
        settlement_cut_.reset();
        usable_ = true;
    }

    struct PreparedFirstHead {
        PreparedFirstHead(const BasicStore* owner, Head candidate, std::string payload, std::shared_ptr<const Verified> value,
                platform::FileEntry bank_entry, platform::FileEntry stage_entry, platform::FileEntry head_entry)
            : store(owner), next(std::move(candidate)), bytes(std::move(payload)), verified(std::move(value)),
              bank(std::move(bank_entry)), staged(std::move(stage_entry)), original_head(std::move(head_entry)) {}
        PreparedFirstHead(const PreparedFirstHead&) = delete;
        PreparedFirstHead& operator=(const PreparedFirstHead&) = delete;
        const BasicStore* store;
        Head next;
        std::string bytes;
        std::shared_ptr<const Verified> verified;
        platform::FileEntry bank, staged, original_head;
    };

    static platform::FileEntry entry(const std::vector<platform::FileEntry>& entries, std::string_view name) {
        const auto found = std::ranges::find(entries, name, &platform::FileEntry::name);
        need(found != entries.end(), "health storage reserved role");
        return *found;
    }

    std::unique_ptr<PreparedFirstHead> prepare_first_head(const Payload& payload, const update::UpdateWindow& window,
            const std::function<void()>& check_source, const std::function<void(CommitStep)>& cut) {
        check(window);
        need(!head_ && !first_head_prepared_ && payload.revision == 1, "health storage requires an unbound first head");
        auto bytes = Model::encode(payload);
        const Head next{0, 1, record::sha(bytes)};
        auto verified = std::make_shared<Verified>(Model::verify(bytes, {next.revision, next.sha256}, expected_));
        const auto entries = resources(window);
        auto prepared = std::make_unique<PreparedFirstHead>(
            this, next, std::move(bytes), std::move(verified), entry(entries, banks[0]), entry(entries, stage), entry(entries, active));
        first_head_prepared_ = true;
        const auto verify_unbound = [&] {
            check_source();
            check(window);
            const auto unused = files_->read(banks[1], bank_bytes);
            need(unused.ok() && zero(unused.bytes), "health storage unused first bank changed");
        };
        verify_unbound();
        const auto bank_frame = frame(bank_magic, prepared->bytes, bank_bytes);
        need(files_->write_allocated_file(prepared->bank, bank_frame, work(window)).ok() &&
            read_frame(banks[0], bank_magic, bank_bytes) == prepared->bytes, "health storage first bank write or readback");
        cut(CommitStep::bank_synced);
        verify_unbound();
        const auto head_body = encode_head(next);
        need(files_->write_allocated_file(prepared->staged, frame(head_magic, head_body, small_bytes), work(window)).ok() &&
            read_frame(stage, head_magic, small_bytes) == head_body, "health storage first staged head write or readback");
        cut(CommitStep::head_staged);
        verify_unbound();
        return prepared;
    }

    CommitResult exchange_first_head(std::unique_ptr<PreparedFirstHead> prepared, const update::UpdateWindow& proof,
            const update::UpdateWindow& startup, const std::function<void()>& authorize,
            const std::function<void(CommitStep)>& cut) {
        need(prepared && prepared->store == this && first_head_prepared_ && !head_, "health storage first head handle mismatch");
        first_head_prepared_ = false;
        try {
            authorize();
            need(startup.live(), "health storage startup expired before head exchange");
            check(proof);
            const auto entries = resources(proof);
            const auto unused = files_->read(banks[1], bank_bytes);
            need(entry(entries, banks[0]) == prepared->bank && entry(entries, stage) == prepared->staged &&
                entry(entries, active) == prepared->original_head && unused.ok() && zero(unused.bytes) &&
                read_frame(banks[0], bank_magic, bank_bytes) == prepared->bytes &&
                read_frame(stage, head_magic, small_bytes) == encode_head(prepared->next) && !read_head(active),
                "health storage prepared first head changed");
            need(proof.live() && startup.live(), "health storage proof expired before head exchange");
        } catch (...) {
            usable_ = false;
            throw;
        }

        try {
            need(files_->exchange_allocated_files(prepared->original_head, prepared->staged, work(proof)).ok(),
                "health storage first head exchange");
            cut(CommitStep::head_exchanged);
            need(startup.live() && files_->sync_directory("").ok(), "health storage first head directory sync");
            cut(CommitStep::directory_synced);
            need(read_head(active) == prepared->next, "health storage first head readback");
            head_ = prepared->next;
            selected_ = std::move(prepared->verified);
            check(startup);
            return {*head_, true};
        } catch (const std::exception& error) {
            usable_ = false;
            throw std::runtime_error("health storage first head indeterminate: " + std::string(error.what()));
        } catch (...) {
            usable_ = false;
            throw std::runtime_error("health storage first head indeterminate after exchange attempt");
        }
    }

    std::string read_raw_frame(std::string_view name,std::size_t bytes) const {
        auto raw=files_->read(name,bytes);
        need(raw.ok(),"health storage resource unreadable");
        return std::move(raw.bytes);
    }
    std::optional<std::string> read_frame(std::string_view name,std::string_view magic,std::size_t bytes) const{
        return unframe(read_raw_frame(name,bytes),magic,bytes);
    }
    std::optional<Head> read_head(std::string_view name) const{
        const auto body=read_frame(name,head_magic,small_bytes);return body?std::optional(decode_head(*body)):std::nullopt;
    }
    std::vector<platform::FileEntry> resources(const update::UpdateWindow& window) const{
        need(window.live()&&files_->check_root().ok(),"health storage resource window/root");
        const auto root=files_->root_identity();const auto listing=files_->list("",6);
        need(root.ok()&&root.identity==root_&&listing.ok()&&listing.entries.size()==6,"health storage root inventory");
        // The adapter reserves owner.lock as a control file: validate its
        // protected list entry and held lease, never read it as a payload.
        std::set<std::pair<std::uint64_t,std::uint64_t>> distinct;
        for(const auto& file:listing.entries){
            need(!file.directory&&file.identity.device==root_.device&&distinct.emplace(file.identity.device,file.identity.inode).second,
                 "health storage duplicate resource inode");
            if(file.name=="owner.lock"){need(file.identity==lock_&&file.bytes==0,"health storage owner lock changed");continue;}
            const auto found=originals_.find(file.name);need(found!=originals_.end()&&file.bytes==found->second.bytes,"health storage resource shape");
            if(file.name==active||file.name==stage){
                need(file.identity==originals_.at(std::string(active)).identity||file.identity==originals_.at(std::string(stage)).identity,
                     "health storage original head inode changed");
            }else{need(file.identity==found->second.identity,"health storage original inode changed");}
            need(files_->verify_allocated_file(file,work(window)).ok(),"health storage original extents missing");
        }
        const auto raw=files_->read(binding,small_bytes);need(raw.ok()&&raw.bytes==binding_frame_,"health storage binding changed");
        return listing.entries;
    }
    void load(const update::UpdateWindow& window){
        head_=read_head(active);
        if(head_){
            const auto body=read_frame(banks.at(head_->bank),bank_magic,bank_bytes);need(body.has_value(),"health storage selected bank empty");
            selected_=std::make_shared<Verified>(Model::verify(*body,{head_->revision,head_->sha256},expected_));
        }else{
            const auto unused=files_->read(banks[1],bank_bytes);need(unused.ok()&&zero(unused.bytes),"health storage lost committed head");
            // The first candidate/stage may be incomplete. It is unselected
            // evidence, never a head to promote or a no-effect assertion.
        }
        need(window.live(),"health storage load expired");
    }
    std::unique_ptr<platform::DurableFiles> files_;
    rauc_install_record::Intent expected_;
    platform::FileNodeId root_,lock_;
    std::map<std::string,platform::FileEntry> originals_;
    std::string binding_frame_;
    std::optional<Head> head_;
    std::shared_ptr<const Verified> selected_;
    std::optional<SettlementCut> settlement_cut_;
    bool usable_{true};
    bool first_head_prepared_{};
};
using Store=BasicStore<CheckpointModel>;
} // namespace sbk::edge::rauc_health_checkpoint_store

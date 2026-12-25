#pragma once
#include "rauc_install_journal.hpp"
#include "rauc_journal_readers.hpp"

namespace sbk::edge::rauc_activation_recovery {
namespace journal=rauc_install_journal;
namespace activation=rauc_activation_record;
namespace install=rauc_install_record;
namespace readers=root_journal_readers;
enum class Action {fresh,retry_draft,retry_intent,discard_partial,observe};
struct Decision {
    Action action{Action::observe};
    std::optional<activation::Intent> intent;
    std::string draft_sha256;
};
inline std::array<unsigned char,16> nonce(std::string_view operation) {
    boot_effect_lab::need(install::record::hex(operation,32),"activation retry operation");std::array<unsigned char,16> out{};
    const auto digit=[](char c)->unsigned{return c<='9'?static_cast<unsigned>(c-'0'):static_cast<unsigned>(c-'a'+10);};
    for(std::size_t i=0;i<out.size();++i){out[i]=static_cast<unsigned char>((digit(operation[2*i])<<4U)|digit(operation[2*i+1]));}return out;
}
// Policy only. Root must pin actual boot/images/NOR and global owner lease.
inline Decision choose(const journal::State& state,const std::optional<std::string>& draft,std::string_view boot,
    install::Slot running,const install::NorStamp& observed) {
    boot_effect_lab::need(state.latest&&state.latest->receipt&&!state.latest->receipt->recovered&&
        state.latest->receipt->outcome==install::Readback::installed,"activation recovery needs verified installed image");
    const auto& installed=*state.latest;
    if(state.latest_activation){
        const auto& active=*state.latest_activation;
        if(active.receipt||active.intent.version!=2||state.staging||boot!=active.intent.boot||running!=active.intent.source||
            observed!=active.intent.before){return {Action::observe,active.intent,{}};}
        return {Action::retry_intent,active.intent,{}};
    }
    boot_effect_lab::need(boot==installed.intent.boot&&running==installed.intent.source&&observed==installed.receipt->observed.nor,
        "activation unpublished recovery scope changed");
    if(!state.staging){boot_effect_lab::need(!draft,"unowned activation draft");return {Action::fresh,{}, {}};}
    boot_effect_lab::need(state.staging->kind==journal::Kind::activation_intent&&state.staging->generation==installed.intent.generation&&draft,
        "activation foreign pending publication");
    const auto parsed=activation::decode_intent(*draft);
    if(parsed){
        boot_effect_lab::need(activation::encode(*parsed)==*draft&&activation::bound(*parsed,installed.bytes,install::encode_receipt(*installed.receipt))&&
            parsed->boot==boot&&parsed->source==running&&parsed->before==observed,"activation draft identity mismatch");
        return {Action::retry_draft,parsed,{}};
    }
    boot_effect_lab::need(install::Json::parse(*draft,nullptr,false).is_discarded(),"complete foreign activation draft");
    return {Action::discard_partial,{},install::record::sha(*draft)};
}
inline bool reader_floor(const std::optional<readers::InstallSupport>& current,const std::optional<readers::InstallSupport>& candidate,
    const std::optional<readers::InstallFacts>& observed,unsigned protocol,bool writing) {
    if(!current||!candidate||!observed||(protocol!=1&&protocol!=2)){return false;}
    if(writing&&(!current->values[4].write||!readers::contains(*current->values[4].write,{protocol,protocol}))){return false;}
    // Prospective intent/receipt requirements do not replace observed inventory.
    auto required=*observed;auto& intent=required.present[4];
    if(intent){intent->minimum=std::min(intent->minimum,protocol);intent->maximum=std::max(intent->maximum,protocol);}
    else{intent=readers::Range{protocol,protocol};}
    required.present[5]=readers::Range{1,1};
    return readers::declares_generation_writer(candidate)&&readers::generation_readers_compatible(current,candidate,required);
}
inline bool mapped_terminal(activation::Readback outcome,bool metadata_committed,bool dispatch_published){
    boot_effect_lab::need(outcome==activation::Readback::unchanged||
        (outcome==activation::Readback::activated&&metadata_committed&&dispatch_published),
        "COW activated readback requires committed metadata and a durable dispatch witness");
    return dispatch_published;
}
} // namespace sbk::edge::rauc_activation_recovery

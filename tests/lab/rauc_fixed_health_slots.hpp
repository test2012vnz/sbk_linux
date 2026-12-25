#pragma once

#include "rauc_install_journal.hpp"
#include "rauc_health_plan_record.hpp"

#include <array>
#include <set>

namespace sbk::edge::rauc_fixed_health_slots {
namespace install=rauc_install_record;
namespace record=boot_effect_record;
namespace channel=update::development;
using boot_effect_lab::need;

// Keep keys in lexical order, as stored by RootJobRecordStore.
enum class Role : std::size_t { admission, good, intent, outcome, plan, receipt, count };
inline constexpr std::size_t maximum_boots=4;
inline constexpr std::size_t roles=static_cast<std::size_t>(Role::count);
inline constexpr std::size_t slots=maximum_boots*roles;
using Payloads=std::array<std::string_view,slots>;

inline std::size_t position(std::size_t boot,Role role){return boot*roles+static_cast<std::size_t>(role);}
inline std::string key(std::size_t index){
    constexpr std::array names{"admission","good","intent","outcome","plan","receipt"};
    return "journal-health"+std::to_string(index/roles)+'-'+names.at(index%roles);
}
inline std::optional<Role> role(std::string_view name){
    if(name.starts_with("health-admission-")){return Role::admission;}
    if(name.starts_with("last-good-")){return Role::good;}
    if(name.starts_with("health-plan-")){return Role::plan;}
    if(name.starts_with("healthy-")){
        if(name.ends_with("-intent.json")){return Role::intent;}
        if(name.ends_with("-outcome.json")){return Role::outcome;}
        if(name.ends_with("-receipt.json")){return Role::receipt;}
    }
    return {};
}

struct Admission { std::string boot,slot,proof,native_sha256; };
inline Admission admission(std::string_view raw,const install::Intent& planned){
    const auto value=root_reader_source::json(raw);
    record::exact(value,{"format","version","native_sha256","admission"});
    const auto native=value.at("native_sha256").get<std::string>();
    need(value.at("format")=="sbk.edge.native-health-admission"&&record::integer(value.at("version"),1)==1&&
         record::hex(native,64),"fixed health admission schema");
    auto proof=value.at("admission").get<std::string>();
    const auto reply=channel::decode_confirmation_response(proof);
    need(reply&&reply->method==channel::ConfirmationMethod::inspect&&reply->observation&&
         reply->observation->phase==update::BackendPhase::trial&&channel::encode_confirmation_response(*reply)==proof,
         "fixed health admission proof");
    const auto& binding=reply->observation->binding;
    const bool target=binding.slot==install::slot_name(planned.target);
    need(boot_effect_lab::hs(binding.job)==planned.job&&(target||binding.slot==install::slot_name(planned.source))&&
         boot_effect_lab::hs(binding.release)==(target?planned.candidate_sha256:planned.source_sha256),"fixed health admission installation scope");
    return {boot_effect_lab::hs(binding.boot),binding.slot,std::move(proof),native};
}
inline std::string compact_boot(const record::Json& value){
    auto boot=value.at("boot").get<std::string>();
    std::erase(boot,'-');
    return boot;
}

struct Boot { std::string id,operation; };
struct View {
    std::array<Boot,maximum_boots> boots;
    rauc_record_publication::Records records;
};
inline View inspect(const Payloads& rows,const install::Intent& planned){
    View view;
    std::set<std::string> distinct_boots,distinct_operations;
    const auto add=[&](std::string name,std::string_view raw){
        need(view.records.emplace(std::move(name),raw).second,"duplicate fixed health record");
    };
    for(std::size_t i=0;i<maximum_boots;++i){
        const auto raw=rows[position(i,Role::admission)];
        const auto intent=rows[position(i,Role::intent)];
        const auto plan=rows[position(i,Role::plan)];
        const auto receipt=rows[position(i,Role::receipt)];
        const auto outcome=rows[position(i,Role::outcome)];
        const auto good=rows[position(i,Role::good)];
        if(raw.empty()){
            need(intent.empty()&&plan.empty()&&receipt.empty()&&outcome.empty()&&good.empty(),"fixed health role without admission");
            continue;
        }
        const auto admitted=admission(raw,planned);
        need(distinct_boots.insert(admitted.boot).second,"duplicate fixed health boot");
        view.boots[i].id=admitted.boot;
        add("health-admission-"+admitted.boot+".json",raw);
        if(intent.empty()){
            need(plan.empty()&&receipt.empty()&&outcome.empty()&&good.empty(),"fixed health role without intent");
            continue;
        }
        const auto value=record::parse(intent,record::Kind::intent);
        need(value&&value->at("version")==5&&compact_boot(*value)==admitted.boot&&
             value->at("action")=="rauc-healthy-"+admitted.slot&&value->at("context").at("admission")==admitted.proof&&
             value->at("context").at("native_admission_sha256")==admitted.native_sha256,"fixed health intent admission binding");
        const auto operation=value->at("operation").get<std::string>();
        need(distinct_operations.insert(operation).second,"duplicate fixed health operation");
        view.boots[i].operation=operation;
        const auto prefix="healthy-"+operation+'-';
        add(prefix+"intent.json",intent);
        if(!plan.empty()){
            const auto decoded=rauc_health_plan_record::decode(plan);
            need(decoded&&decoded->expected.operation==operation&&decoded->expected.generation==planned.generation,
                 "fixed health plan binding");
            add("health-plan-"+operation+".json",plan);
        }
        if(!receipt.empty()){
            need(!plan.empty()&&outcome.empty()&&receipt==rauc_health_plan_record::expected_receipt(intent),"fixed health receipt binding");
            add(prefix+"receipt.json",receipt);
        }
        if(!outcome.empty()){
            const auto decoded=record::parse(outcome,record::Kind::no_effect);
            need(decoded&&decoded->at("version")==2&&record::same_no_effect(intent,*decoded),"fixed health outcome binding");
            add(prefix+"outcome.json",outcome);
        }
        if(!good.empty()){
            const auto decoded=rauc_last_good_record::decode(good);
            need(decoded&&!receipt.empty()&&decoded->generation==planned.generation&&decoded->operation==operation&&
                 decoded->boot==value->at("boot").get<std::string>(),"fixed health last-good binding");
            add(rauc_install_journal::Leaf{decoded->generation,rauc_install_journal::Kind::last_good,decoded->revision}.name(),good);
        }
    }
    return view;
}

inline std::size_t destination(Role kind,std::string_view name,std::string_view raw,const View& current,const install::Intent& planned){
    std::string id;
    if(kind==Role::admission){id=admission(raw,planned).boot;}
    else if(kind==Role::intent){
        const auto intent=record::parse(raw,record::Kind::intent);
        need(intent.has_value(),"fixed health intent format");
        id=compact_boot(*intent);
    }else if(kind==Role::good){
        const auto good=rauc_last_good_record::decode(raw);
        need(good.has_value(),"fixed health last-good format");
        id=good->operation;
    }else{id=name.substr(kind==Role::plan?12U:8U,32);}
    for(std::size_t i=0;i<maximum_boots;++i){
        const auto& boot=current.boots[i];
        if(!id.empty()&&id==(kind==Role::admission||kind==Role::intent?boot.id:boot.operation)){return position(i,kind);}
    }
    if(kind==Role::admission){
        for(std::size_t i=0;i<maximum_boots;++i){if(current.boots[i].id.empty()){return position(i,kind);}}
    }
    throw std::runtime_error("fixed health boot capacity or scope");
}
} // namespace sbk::edge::rauc_fixed_health_slots

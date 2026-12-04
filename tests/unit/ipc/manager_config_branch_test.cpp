#include <sbk_edge/ipc/manager_config/client.hpp>
#include <sbk_edge/ipc/manager_config/codec.hpp>
#include <sbk_edge/ipc/manager_config/server.hpp>
#include <sbk_edge/ipc/query.hpp>
#include "manager_config/v1/manager_config.pb.h"
#include "support/durable_test_support.hpp"
#include "common.hpp"
#include <gtest/gtest.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/dynamic_message.h>
#include <atomic>
#include <functional>
#include <stdexcept>

namespace {
using namespace sbk::edge;
namespace mc=ipc::manager_config;
namespace wire=mc::v1;
using namespace std::chrono_literals;
ipc::Uuid id(std::uint8_t n) { ipc::Uuid value{}; value.back()=n; return value; }
ipc::ProfileHash digest(std::uint8_t n=1) { ipc::ProfileHash value{}; value.back()=n; return value; }
mc::Limits extended{mc::branch_request_cap,mc::legacy_reply_cap};
ipc::Header header(ipc::MessageKind kind) {
    ipc::Header h; h.kind=kind; h.request_id=id(1); h.client_instance=id(2); h.host_boot=id(3);
    h.clock={ipc::ClockMode::time_namespace,5,6}; h.sampled_ns=kind==ipc::MessageKind::request?100:200; h.deadline_ns=1000;
    if (kind==ipc::MessageKind::request) { h.expected_server=id(4); } else { h.server_instance=id(4); }
    return h;
}
mc::BranchRequest request(mc::BranchAction action=mc::BranchAction::prepare) {
    return {action,id(10),id(11),std::string(mc::branch_plan_cap,'x'),digest()};
}
mc::BranchReply observed() {
    mc::BranchStorageLimits limits{1024,8192,1024,1024,8192,16,64,131072,16384};
    mc::BranchPrepared prepared{digest(2),8192,limits,{{id(30),"local",id(31),1,id(32)}},true};
    return {mc::BranchAction::query,id(10),id(20),150,mc::BranchDisposition::observed,digest(),
        mc::BranchRecord{id(21),id(11),id(22),id(23),id(24),1,true,true,std::move(prepared)}};
}
std::string encode(const mc::Message& m,mc::Limits limits=extended) {
    const auto size=mc::encoded_size(m,m.header.kind,limits); if (!size.value) { return {}; }
    std::string bytes(*size.value,'\0');
    return mc::encode_into(m,m.header.kind,bytes,limits).successful()?bytes:std::string{};
}
wire::Envelope raw(const mc::Message& m) {
    wire::Envelope result; if (!result.ParseFromString(encode(m))) { throw std::runtime_error("branch wire fixture"); } return result;
}
TEST(ManagerConfigBranch, CapabilityAndLargerRequestNeedExplicitEnableAndOffer) {
    mc::HelloRequest hello; hello.supported={std::string(mc::config_branches_v1)}; hello.required=hello.supported;
    hello.branch_request_bytes=mc::branch_request_cap;
    EXPECT_FALSE(mc::negotiate(hello,"test"));
    const auto selected=mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true);
    ASSERT_TRUE(selected); EXPECT_EQ(selected->features,hello.required); EXPECT_EQ(selected->limits.request,mc::branch_request_cap);
    hello.branch_request_bytes.reset();
    EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true));
    hello.required.clear(); hello.supported.clear();
    const auto legacy=mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true);
    ASSERT_TRUE(legacy); EXPECT_EQ(legacy->limits.request,mc::request_cap);
    hello.supported={std::string(mc::config_branches_v1)}; hello.branch_request_bytes=mc::branch_request_cap;
    const auto old_server=mc::negotiate(hello,"test"); ASSERT_TRUE(old_server);
    EXPECT_EQ(old_server->limits.request,mc::request_cap); EXPECT_TRUE(old_server->features.empty());
    hello.limits.request=mc::branch_request_cap; EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true));
    hello.limits.request=mc::request_cap; hello.branch_request_bytes=mc::branch_request_cap+1;
    EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true));
    hello.branch_request_bytes=mc::branch_request_cap; hello.supported.clear();
    EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true));
}
TEST(ManagerConfigBranch, FullSizedPlansRoundtripOnlyWithinNewRequestBudget) {
    for (const auto action:{mc::BranchAction::prepare,mc::BranchAction::recover}) {
        const mc::Message m{header(ipc::MessageKind::request),request(action)};
        EXPECT_FALSE(mc::encoded_size(m,ipc::MessageKind::request).successful());
        const auto bytes=encode(m); ASSERT_GT(bytes.size(),mc::request_cap); ASSERT_LE(bytes.size(),mc::branch_request_cap);
        const auto decoded=mc::decode(bytes,ipc::MessageKind::request,extended); ASSERT_TRUE(decoded.value);
        EXPECT_EQ(std::get<mc::BranchRequest>(decoded.value->payload),std::get<mc::BranchRequest>(m.payload));
        EXPECT_EQ(mc::decode(bytes,ipc::MessageKind::request).error,ipc::CodecError::resource_limit);
    }
    auto q=request(); q.plan->push_back('x'); EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q=request(); q.plan->clear(); EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q=request(); q.plan->at(3)='\0'; EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q=request(); q.trace.reset(); EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q=request(); q.plan_sha256.reset(); EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q=request(mc::BranchAction::query); EXPECT_TRUE(encode({header(ipc::MessageKind::request),q}).empty());
    q.plan.reset(); q.trace.reset(); EXPECT_FALSE(encode({header(ipc::MessageKind::request),q}).empty());
}
TEST(ManagerConfigBranch, LegacyDescriptorReadsExtendedHelloWithOriginalLimits) {
    google::protobuf::DescriptorPool pool;
    std::function<bool(const google::protobuf::FileDescriptor*)> add=[&](const auto* original) {
        if (pool.FindFileByName(original->name())) { return true; }
        for (int i=0;i<original->dependency_count();++i) { if (!add(original->dependency(i))) { return false; } }
        google::protobuf::FileDescriptorProto file; original->CopyTo(&file);
        if (file.name()=="manager_config/v1/manager_config.proto") {
            for (int i=file.message_type_size()-1;i>=0;--i) {
                auto* message=file.mutable_message_type(i);
                if (message->name().starts_with("Branch")) { file.mutable_message_type()->DeleteSubrange(i,1); continue; }
                for (int j=message->field_size()-1;j>=0;--j) {
                    const auto number=message->field(j).number();
                    if ((message->name()=="HelloRequest" && number==6) || (message->name()=="Envelope" && (number==62 || number==63))) {
                        message->mutable_field()->DeleteSubrange(j,1);
                    }
                }
                for (int j=message->oneof_decl_size()-1;j>=0;--j) {
                    if (message->name()=="HelloRequest" && message->oneof_decl(j).name()=="_branch_request_bytes") {
                        if (j!=message->oneof_decl_size()-1) { return false; }
                        message->mutable_oneof_decl()->DeleteSubrange(j,1);
                    }
                }
            }
            for (int i=file.enum_type_size()-1;i>=0;--i) {
                if (file.enum_type(i).name().starts_with("Branch")) { file.mutable_enum_type()->DeleteSubrange(i,1); }
            }
        }
        return pool.BuildFile(file)!=nullptr;
    };
    ASSERT_TRUE(add(wire::Envelope::descriptor()->file()));
    const auto* descriptor=pool.FindMessageTypeByName("sbk.edge.ipc.manager_config.v1.Envelope"); ASSERT_TRUE(descriptor);
    google::protobuf::DynamicMessageFactory factory(&pool);
    auto legacy=std::unique_ptr<google::protobuf::Message>(factory.GetPrototype(descriptor)->New());
    mc::HelloRequest hello; hello.supported={std::string(mc::config_branches_v1)}; hello.branch_request_bytes=mc::branch_request_cap;
    auto h=header(ipc::MessageKind::request); h.expected_server.reset(); const auto bytes=encode({h,hello});
    ASSERT_FALSE(bytes.empty()); ASSERT_TRUE(legacy->ParseFromString(bytes));
    const auto& body=legacy->GetReflection()->GetMessage(*legacy,descriptor->FindFieldByNumber(32));
    const auto& unknown=body.GetReflection()->GetUnknownFields(body); ASSERT_EQ(unknown.field_count(),1); EXPECT_EQ(unknown.field(0).number(),6);
    const auto& limits=body.GetReflection()->GetMessage(body,body.GetDescriptor()->FindFieldByNumber(5));
    EXPECT_EQ(limits.GetReflection()->GetUInt32(limits,limits.GetDescriptor()->FindFieldByNumber(1)),mc::request_cap);
    EXPECT_TRUE(mc::decode(bytes,ipc::MessageKind::request).successful());
}
TEST(ManagerConfigBranch, PreparedEvidenceRoundtripAndCorrelationAreBounded) {
    const auto value=observed(); const mc::Message reply{header(ipc::MessageKind::reply),value};
    const auto bytes=encode(reply); ASSERT_FALSE(bytes.empty()); EXPECT_LE(bytes.size(),mc::branch_reply_cap);
    const auto decoded=mc::decode(bytes,ipc::MessageKind::reply); ASSERT_TRUE(decoded.value);
    EXPECT_EQ(std::get<mc::BranchReply>(decoded.value->payload),value);
    EXPECT_EQ(mc::required_reply_feature(value),mc::config_branches_v1);
    mc::Message query{header(ipc::MessageKind::request),mc::BranchRequest{mc::BranchAction::query,id(10),{},{},digest()}};
    EXPECT_TRUE(mc::correlates(query,reply)); auto changed=reply;
    std::get<mc::BranchReply>(changed.payload).operation=id(99); EXPECT_FALSE(mc::correlates(query,changed));
    changed=reply; std::get<mc::BranchReply>(changed.payload).plan_sha256=digest(99); EXPECT_FALSE(mc::correlates(query,changed));
    changed=reply; std::get<mc::BranchReply>(changed.payload).sampled_ns=99; EXPECT_FALSE(mc::correlates(query,changed));
    changed=reply; auto& status=std::get<mc::BranchReply>(changed.payload);
    status.disposition=mc::BranchDisposition::unknown; status.record.reset(); status.plan_sha256.reset();
    EXPECT_TRUE(mc::correlates(query,changed)); EXPECT_FALSE(encode(changed).empty());
}
TEST(ManagerConfigBranch, AdmissionCannotContainPreparedProofAndRecordMustBeConsistent) {
    auto value=observed(); value.action=mc::BranchAction::prepare; value.disposition=mc::BranchDisposition::admitted;
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
    value.record.reset(); EXPECT_FALSE(encode({header(ipc::MessageKind::reply),value}).empty());
    value=observed(); value.record->eligible=false; EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
    value=observed(); value.record->prepared.reset(); EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
    value=observed(); value.record->prepared->versions.push_back(value.record->prepared->versions.front());
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
    value=observed(); value.record->prepared->limits.retained_generations=17;
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
    value=observed(); value.record->prepared->reserved_bytes=value.record->prepared->limits.quota_bytes+1;
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),value}).empty());
}
TEST(ManagerConfigBranch, StrictScanRejectsUnknownDuplicateWrongTypeAndMissingFields) {
    const mc::Message m{header(ipc::MessageKind::request),request()};
    for (int field=1;field<=5;++field) {
        auto wire=raw(m); auto* body=wire.mutable_branch_request();
        body->GetReflection()->ClearField(body,body->GetDescriptor()->FindFieldByNumber(field));
        EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::request,extended).successful())<<field;
    }
    auto wire=raw(m); auto* body=wire.mutable_branch_request();
    body->GetReflection()->MutableUnknownFields(body)->AddVarint(99,1);
    EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::request,extended).successful());
    wire=raw(m); body=wire.mutable_branch_request(); body->GetReflection()->MutableUnknownFields(body)->AddVarint(1,1);
    EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::request,extended).successful());
    wire=raw(m); wire.mutable_branch_request()->set_plan_sha256(std::string(33,'x'));
    EXPECT_EQ(mc::decode(wire.SerializeAsString(),ipc::MessageKind::request,extended).error,ipc::CodecError::resource_limit);
    wire=raw({header(ipc::MessageKind::reply),observed()}); auto* record=wire.mutable_branch_reply()->mutable_record();
    record->clear_verified(); record->GetReflection()->MutableUnknownFields(record)->AddVarint(8,2);
    EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::reply).successful());
    wire=raw({header(ipc::MessageKind::reply),observed()}); auto* prepared=wire.mutable_branch_reply()->mutable_record()->mutable_prepared();
    while (prepared->versions_size()<9) { *prepared->add_versions()=prepared->versions(0); }
    EXPECT_EQ(mc::decode(wire.SerializeAsString(),ipc::MessageKind::reply).error,ipc::CodecError::resource_limit);
}
TEST(ManagerConfigBranch, ExtensionDoesNotWidenLegacyFramesOrTransportTtl) {
    auto wire=raw({header(ipc::MessageKind::request),mc::GetOwnerStatus{}});
    wire.GetReflection()->MutableUnknownFields(&wire)->AddLengthDelimited(64,std::string(mc::request_cap,'x'));
    EXPECT_EQ(mc::decode(wire.SerializeAsString(),ipc::MessageKind::request,extended).error,ipc::CodecError::resource_limit);
    wire=raw({header(ipc::MessageKind::reply),observed()});
    wire.GetReflection()->MutableUnknownFields(&wire)->AddLengthDelimited(64,std::string(mc::branch_reply_cap,'x'));
    EXPECT_EQ(mc::decode(wire.SerializeAsString(),ipc::MessageKind::reply).error,ipc::CodecError::resource_limit);
    auto h=header(ipc::MessageKind::request); h.deadline_ns=h.sampled_ns+ipc::limits::max_ttl_ns+1;
    EXPECT_TRUE(encode({h,request()}).empty());
}
class BranchHandler final : public mc::Handler {
public:
    std::atomic<unsigned> calls{};
    void tick(std::int64_t) override {}
    void closed() noexcept override {}
    std::optional<mc::Payload> handle(const mc::RequestContext& ctx,const mc::Payload& payload) override {
        const auto* r=std::get_if<mc::BranchRequest>(&payload); if (!r) { return mc::Error{ipc::ErrorCode::unsupported_operation}; }
        ++calls;
        return mc::BranchReply{r->action,r->operation,id(80),ctx.now_ns,mc::BranchDisposition::admitted,r->plan_sha256,{}};
    }
};
struct Transport {
    file_test::TempRoot directory,keys;
    struct Mask { mode_t previous{::umask(0177)}; ~Mask() { ::umask(previous); } } mask;
    std::shared_ptr<BranchHandler> handler=std::make_shared<BranchHandler>();
    Transport() { for (const auto* name:{"server","operator","catalog","legacy","maintenance"}) { ipc::create_lab_keypair(keys.path,name); } }
    mc::ServerOptions server() {
        mc::ServerOptions options; options.directory=directory.path; options.secret_key=keys.path/"server.secret"; options.handler=handler;
        options.peers={{keys.path/"operator.public","operator",static_cast<unsigned>(mc::Role::branch_operator)},
            {keys.path/"catalog.public","catalog",static_cast<unsigned>(mc::Role::catalog_reader)},
            {keys.path/"legacy.public","legacy",static_cast<unsigned>(mc::Role::branch_operator)},
            {keys.path/"maintenance.public","maintenance",static_cast<unsigned>(mc::Role::source_maintenance_operator)}};
        options.resource_profile=ipc::ResourceProfile::low_memory_256_mib; return options;
    }
    mc::ClientOptions client(std::string_view name) {
        mc::ClientOptions options; options.directory=directory.path; options.secret_key=keys.path/(std::string(name)+".secret");
        options.public_key=keys.path/(std::string(name)+".public"); options.server_key=keys.path/"server.public";
        options.offer_config_branches=true; return options;
    }
};
TEST(ManagerConfigBranch, TransportAcceptsFullPlanOnlyForNegotiatedDedicatedRole) {
    Transport fixture; auto settings=fixture.server(); settings.enable_config_branches=true; mc::Server server(settings); server.start();
    auto options=fixture.client("operator"); options.required_features={std::string(mc::config_branches_v1)};
    mc::Client authorized(options); const auto result=authorized.call(request(),std::chrono::steady_clock::now()+2s);
    ASSERT_TRUE(result.value); ASSERT_TRUE(std::holds_alternative<mc::BranchReply>(result.value->payload));
    EXPECT_EQ(fixture.handler->calls.load(),1U);
    auto no_offer=fixture.client("legacy"); no_offer.offer_config_branches=false; mc::Client legacy(no_offer);
    EXPECT_EQ(legacy.call(request(),std::chrono::steady_clock::now()+2s).error,ipc::CodecError::unsupported_feature);
    mc::Client catalog(fixture.client("catalog"));
    EXPECT_EQ(catalog.call(request(),std::chrono::steady_clock::now()+2s).error,ipc::CodecError::unsupported_feature);
    EXPECT_EQ(fixture.handler->calls.load(),1U);
}
TEST(ManagerConfigBranch, ServerFeatureRemainsDisabledByDefault) {
    Transport fixture; mc::Server server(fixture.server()); server.start(); mc::Client client(fixture.client("operator"));
    const auto legacy=client.call(mc::GetOwnerStatus{},std::chrono::steady_clock::now()+2s);
    ASSERT_TRUE(legacy.value); ASSERT_TRUE(std::holds_alternative<mc::Error>(legacy.value->payload));
    EXPECT_EQ(std::get<mc::Error>(legacy.value->payload).code,ipc::ErrorCode::forbidden);
    EXPECT_EQ(client.call(request(),std::chrono::steady_clock::now()+2s).error,ipc::CodecError::unsupported_feature);
    EXPECT_EQ(fixture.handler->calls.load(),0U);
}
class DirectPeer {
public:
    DirectPeer(const Transport& fixture,std::string_view name):socket_(*context_,zmq::socket_type::dealer) {
        ipc::transport::configure(socket_,mc::legacy_reply_cap); socket_.set(zmq::sockopt::immediate,1);
        ipc::transport::client_keys(socket_,{fixture.directory.path,fixture.keys.path/(std::string(name)+".secret"),
            fixture.keys.path/(std::string(name)+".public"),fixture.keys.path/"server.public",{},false});
        socket_.connect(platform::linux::query_endpoint_uri(fixture.directory.path));
    }
    mc::Message exchange(mc::Payload payload) {
        const auto now=clock_.check(); if (!now) { throw std::runtime_error("branch direct clock"); }
        auto h=header(ipc::MessageKind::request); h.request_id=ipc::transport::uuid(); h.client_instance=client_;
        h.host_boot=clock_.boot(); h.clock=clock_.identity(); h.sampled_ns=*now; h.deadline_ns=*now+1'000'000'000;
        h.expected_server=server_; mc::Message sent{h,std::move(payload)}; const auto bytes=encode(sent);
        if (bytes.empty()) { throw std::runtime_error("branch direct encoding"); }
        const auto until=std::chrono::steady_clock::now()+1s; bool delivered=false;
        while (std::chrono::steady_clock::now()<until) {
            if (!delivered) { delivered=socket_.send(zmq::buffer(bytes),zmq::send_flags::dontwait).has_value(); }
            if (!ipc::transport::readable(socket_,5)) { continue; }
            zmq::message_t frame;
            if (!socket_.recv(frame,zmq::recv_flags::dontwait) || frame.more()) { throw std::runtime_error("branch direct framing"); }
            auto decoded=mc::decode({static_cast<const char*>(frame.data()),frame.size()},ipc::MessageKind::reply);
            if (!decoded.value || !mc::correlates(sent,*decoded.value)) { throw std::runtime_error("branch direct reply"); }
            server_=decoded.value->header.server_instance; return std::move(*decoded.value);
        }
        throw std::runtime_error("branch direct timeout");
    }
private:
    std::shared_ptr<zmq::context_t> context_=ipc::transport::shared_context();
    zmq::socket_t socket_;
    ipc::transport::Clock clock_{{}};
    ipc::Uuid client_=ipc::transport::uuid();
    std::optional<ipc::Uuid> server_;
};
TEST(ManagerConfigBranch, RawPeerCannotBypassFeatureOrDedicatedRole) {
    Transport fixture; auto options=fixture.server(); options.enable_config_branches=true; mc::Server server(options); server.start();
    for (const auto* who:{"operator","catalog"}) {
        DirectPeer peer(fixture,who); mc::HelloRequest hello;
        ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(hello).payload));
        auto short_request=request(); short_request.plan="{}";
        const auto result=peer.exchange(short_request); const auto* error=std::get_if<mc::Error>(&result.payload);
        ASSERT_TRUE(error); EXPECT_EQ(error->code,std::string_view(who)=="operator"?ipc::ErrorCode::unsupported_feature:ipc::ErrorCode::forbidden);
    }
    EXPECT_EQ(fixture.handler->calls.load(),0U);
}
mc::BranchRequest hold_request() {
    auto q=request(mc::BranchAction::hold_source);q.plan="{}";q.registry_revision=1;
    q.active_expected=mc::Version{id(30),"local",id(31),1,id(32)};return q;
}
mc::BranchReply maintenance_reply() {
    const auto v=*hold_request().active_expected;
    return {mc::BranchAction::query_maintenance,id(10),id(20),150,mc::BranchDisposition::observed,digest(),{},2,
        mc::BranchMaintenance{id(10),id(21),id(22),id(25),id(11),id(24),id(22),v,v,mc::BranchChangeSource::service,1,true,{}}};
}
TEST(ManagerConfigMaintenance, ExplicitFeatureRequiresBranchBudgetAndEnable) {
    mc::HelloRequest hello;hello.supported={std::string(mc::config_branches_v1),std::string(mc::source_maintenance_v1)};
    hello.required=hello.supported;hello.branch_request_bytes=mc::branch_request_cap;
    EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true,false));
    EXPECT_FALSE(mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,false,true));
    const auto selected=mc::negotiate(hello,"test",{},false,false,false,false,false,false,false,true,true);
    ASSERT_TRUE(selected);EXPECT_EQ(selected->features,hello.required);EXPECT_EQ(selected->limits.request,mc::branch_request_cap);
    auto bad=*selected;bad.features={std::string(mc::source_maintenance_v1)};bad.limits.request=mc::request_cap;
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),bad}).empty());
}
TEST(ManagerConfigMaintenance, RequestShapesAndFullActiveVersionAreClosed) {
    const auto q=hold_request();const auto decoded=mc::decode(encode({header(ipc::MessageKind::request),q}),ipc::MessageKind::request,extended);
    ASSERT_TRUE(decoded.value);EXPECT_EQ(std::get<mc::BranchRequest>(decoded.value->payload),q);
    for(unsigned i=0;i<6;++i){auto bad=q;
        if(i==0){bad.registry_revision=0;}if(i==1){bad.active_expected.reset();}if(i==2){bad.active_expected->revision=0;}
        if(i==3){bad.action=mc::BranchAction::prepare;}if(i==4){bad.action=mc::BranchAction::query_maintenance;}
        if(i==5){bad.action=mc::BranchAction::release_source;}
        EXPECT_TRUE(encode({header(ipc::MessageKind::request),bad}).empty())<<i;
    }
    auto release=q;release.action=mc::BranchAction::release_source;release.registry_revision=0;
    EXPECT_FALSE(encode({header(ipc::MessageKind::request),release}).empty());
}
TEST(ManagerConfigMaintenance, ActualSourceTupleAndReleaseAreValidatedBeforeEncode) {
    const auto good=maintenance_reply();const auto decoded=mc::decode(encode({header(ipc::MessageKind::reply),good}),ipc::MessageKind::reply);
    ASSERT_TRUE(decoded.value);EXPECT_EQ(std::get<mc::BranchReply>(decoded.value->payload),good);
    EXPECT_EQ(mc::required_reply_feature(good),mc::source_maintenance_v1);
    for(unsigned i=0;i<8;++i){auto bad=good;
        if(i==0){bad.registry_revision=0;}if(i==1){bad.maintenance->active.revision=2;}if(i==2){bad.maintenance->active_branch=id(99);}
        if(i==3){bad.maintenance->source=static_cast<mc::BranchChangeSource>(6);}if(i==4){bad.maintenance->actor={};}
        if(i==5){bad.maintenance->release=mc::BranchMaintenanceRelease{id(50),id(51)};}
        if(i==6){bad.action=mc::BranchAction::query;}if(i==7){bad.record=observed().record;}
        EXPECT_TRUE(encode({header(ipc::MessageKind::reply),bad}).empty())<<i;
    }
    auto released=good;released.maintenance->source_verified=false;released.maintenance->release=mc::BranchMaintenanceRelease{id(50),id(51)};
    EXPECT_FALSE(encode({header(ipc::MessageKind::reply),released}).empty());
    released.maintenance->release->operation=released.maintenance->operation;
    EXPECT_TRUE(encode({header(ipc::MessageKind::reply),released}).empty());
}
TEST(ManagerConfigMaintenance, StrictNestedFieldsAndOriginalWorkerSampleAreRequired) {
    const mc::Message original{header(ipc::MessageKind::reply),maintenance_reply()};
    for(int field=1;field<=12;++field){auto wire=raw(original);auto* value=wire.mutable_branch_reply()->mutable_maintenance();
        value->GetReflection()->ClearField(value,value->GetDescriptor()->FindFieldByNumber(field));
        EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::reply).successful())<<field;
    }
    auto wire=raw(original);wire.mutable_branch_reply()->mutable_maintenance()->GetReflection()->MutableUnknownFields(
        wire.mutable_branch_reply()->mutable_maintenance())->AddVarint(99,1);
    EXPECT_FALSE(mc::decode(wire.SerializeAsString(),ipc::MessageKind::reply).successful());
    auto q=hold_request();q.action=mc::BranchAction::query_maintenance;q.trace.reset();q.plan.reset();q.active_expected.reset();q.registry_revision=0;
    const mc::Message request{header(ipc::MessageKind::request),q};EXPECT_TRUE(mc::correlates(request,original));
    auto wrong=original;std::get<mc::BranchReply>(wrong.payload).sampled_ns=99;EXPECT_FALSE(mc::correlates(request,wrong));
    wrong=original;std::get<mc::BranchReply>(wrong.payload).action=mc::BranchAction::query;EXPECT_FALSE(mc::correlates(request,wrong));
}
TEST(ManagerConfigMaintenance, TransportSeparatesMaintenanceRoleAndFeatureFromBranchRole) {
    Transport fixture;auto settings=fixture.server();settings.enable_config_branches=true;settings.enable_source_maintenance=true;
    mc::Server server(settings);server.start();
    auto options=fixture.client("maintenance");options.offer_source_maintenance=true;
    options.required_features={std::string(mc::config_branches_v1),std::string(mc::source_maintenance_v1)};
    mc::Client client(options);const auto result=client.call(hold_request(),std::chrono::steady_clock::now()+2s);
    ASSERT_TRUE(result.value);EXPECT_TRUE(std::holds_alternative<mc::BranchReply>(result.value->payload));EXPECT_EQ(fixture.handler->calls.load(),1U);
    auto branch_options=fixture.client("operator");branch_options.offer_source_maintenance=true;mc::Client ordinary(branch_options);
    EXPECT_EQ(ordinary.call(hold_request(),std::chrono::steady_clock::now()+2s).error,ipc::CodecError::unsupported_feature);
    DirectPeer peer(fixture,"legacy");mc::HelloRequest hello;hello.supported={std::string(mc::config_branches_v1)};hello.branch_request_bytes=mc::branch_request_cap;
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(hello).payload));
    const auto forbidden=peer.exchange(hold_request());ASSERT_TRUE(std::holds_alternative<mc::Error>(forbidden.payload));
    EXPECT_EQ(std::get<mc::Error>(forbidden.payload).code,ipc::ErrorCode::forbidden);EXPECT_EQ(fixture.handler->calls.load(),1U);
}
TEST(ManagerConfigMaintenance, RawMaintenancePrincipalCannotBypassMissingNegotiation) {
    Transport fixture;auto settings=fixture.server();settings.enable_config_branches=true;settings.enable_source_maintenance=true;
    mc::Server server(settings);server.start();DirectPeer peer(fixture,"maintenance");
    ASSERT_TRUE(std::holds_alternative<mc::HelloReply>(peer.exchange(mc::HelloRequest{}).payload));
    const auto reply=peer.exchange(hold_request());ASSERT_TRUE(std::holds_alternative<mc::Error>(reply.payload));
    EXPECT_EQ(std::get<mc::Error>(reply.payload).code,ipc::ErrorCode::unsupported_feature);EXPECT_EQ(fixture.handler->calls.load(),0U);
}
} // namespace

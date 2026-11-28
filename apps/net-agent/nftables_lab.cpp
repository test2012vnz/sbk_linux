#include "nftables_lab.hpp"

#include <sbk_edge/platform/file_input.hpp>

#include <nlohmann/json.hpp>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <map>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <utility>

namespace sbk::edge::net_agent {
namespace {
namespace ln = platform::linux_net;
namespace dh = dhcp_lab;
using namespace std::chrono_literals;
using Json = nlohmann::json;

constexpr std::string_view filter_name = "sbk_nt03_filter";
constexpr std::string_view nat_name = "sbk_nt03_nat";
constexpr std::string_view gate_name = "live_marks";
constexpr std::size_t batch_bytes = 64U * 1024U;
constexpr std::size_t output_bytes = 256U * 1024U;
constexpr std::size_t recovery_bytes = 512U * 1024U;
constexpr std::size_t stderr_bytes = 4U * 1024U;
constexpr auto child_budget = 250ms;
constexpr auto ipsec_child_budget = 750ms;
constexpr auto gate_slack = 450ms;
constexpr auto gate_write_slack = 200ms;
constexpr auto max_gate = 2s;
constexpr auto refresh_interval = 650ms;
constexpr auto report_slack = 300ms;
constexpr std::string_view delete_tables = "delete table inet sbk_nt03_filter\ndelete table ip sbk_nt03_nat\n";

class Fd {
public:
    explicit Fd(int value = -1) : value_(value) {}
    ~Fd() { close(); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const noexcept { return value_; }
    void close() noexcept { if (value_ >= 0) { ::close(std::exchange(value_, -1)); } }
private:
    int value_;
};

bool write_bytes(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        auto n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) { continue; }
        if (n <= 0) { return false; }
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
    return true;
}

bool scope_valid(const LabNamespace& scope) {
    const auto init = ln::init_namespace();
    return init && *init != scope.target && scope.target != scope.supervisor &&
        ln::current_namespace() == scope.target && ln::has_net_admin();
}

class NftProcess {
public:
    NftProcess(std::filesystem::path binary, const std::filesystem::path& library_directory, std::chrono::milliseconds budget)
        : binary_(std::move(binary)), library_environment_("LD_LIBRARY_PATH=" + library_directory.string()), budget_(budget) {}

    ~NftProcess() { (void)reap(); }

    std::optional<std::string> run(bool write, std::string_view input, const OperationWindow& window,
                                   std::size_t output_limit = output_bytes) {
        if (input.size() > batch_bytes || !window.live() || !reap()) { return {}; }
        const auto deadline = std::min(window.deadline, Clock::now() + budget_);
        const auto alive = [&] { return window.live() && Clock::now() < deadline; };
        const Fd data(::memfd_create("sbk-nft", MFD_CLOEXEC | MFD_ALLOW_SEALING));
        if (data.get() < 0 || !write_bytes(data.get(), input) || ::lseek(data.get(), 0, SEEK_SET) < 0 ||
            ::fcntl(data.get(), F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE) < 0) { return {}; }
        std::array<int, 2> out{}, err{};
        if (::pipe2(out.data(), O_CLOEXEC) != 0) { return {}; }
        Fd out_read(out[0]), out_write(out[1]);
        if (::pipe2(err.data(), O_CLOEXEC) != 0) { return {}; }
        Fd err_read(err[0]), err_write(err[1]);
        if (::fcntl(out_read.get(), F_SETFL, O_NONBLOCK) < 0 || ::fcntl(err_read.get(), F_SETFL, O_NONBLOCK) < 0 ||
            !alive() || !spawn(write, data.get(), out_write.get(), err_write.get())) { return {}; }
        out_write.close();
        err_write.close();
        std::string output;
        std::size_t errors{};
        try {
            while (alive()) {
                if (!drain(out_read, output, errors, false, output_limit) ||
                    !drain(err_read, output, errors, true, output_limit)) { break; }
                if (reap() && out_read.get() < 0 && err_read.get() < 0) {
                    return status_ == 0 && alive() ? std::optional{std::move(output)} : std::nullopt;
                }
                const auto pending = std::max(0ms, std::min(10ms, std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now())));
                std::array<pollfd, 2> wait{{{out_read.get(), POLLIN, 0}, {err_read.get(), POLLIN, 0}}};
                if (::poll(wait.data(), wait.size(), static_cast<int>(pending.count())) < 0 && errno != EINTR) { break; }
            }
        } catch (...) {
            cancel();
            throw;
        }
        cancel();
        return {};
    }

private:
    bool spawn(bool write, int input, int output, int error) {
        // The fixture provides trusted absolute executable and optional absolute library directory.
        std::array write_args{const_cast<char*>(binary_.c_str()), const_cast<char*>("-f"), const_cast<char*>("-"),
                              static_cast<char*>(nullptr)};
        std::array read_args{const_cast<char*>(binary_.c_str()), const_cast<char*>("-j"), const_cast<char*>("-s"),
            const_cast<char*>("-n"), const_cast<char*>("list"), const_cast<char*>("ruleset"), static_cast<char*>(nullptr)};
        std::array env{const_cast<char*>("LC_ALL=C"), library_environment_.size() > std::string_view("LD_LIBRARY_PATH=").size()
            ? library_environment_.data() : nullptr, static_cast<char*>(nullptr)};
        posix_spawn_file_actions_t actions;
        if (::posix_spawn_file_actions_init(&actions) != 0) { return false; }
        const bool valid = input > 2 && output > 2 && error > 2 &&
            ::posix_spawn_file_actions_adddup2(&actions, input, STDIN_FILENO) == 0 &&
            ::posix_spawn_file_actions_adddup2(&actions, output, STDOUT_FILENO) == 0 &&
            ::posix_spawn_file_actions_adddup2(&actions, error, STDERR_FILENO) == 0 &&
            ::posix_spawn_file_actions_addclosefrom_np(&actions, 3) == 0;
        const bool spawned = valid && ::posix_spawn(&pid_, binary_.c_str(), &actions, nullptr,
                                                   write ? write_args.data() : read_args.data(), env.data()) == 0;
        ::posix_spawn_file_actions_destroy(&actions);
        if (!spawned) { pid_ = -1; }
        return spawned;
    }

    bool reap() noexcept {
        if (pid_ < 0) { return true; }
        const auto n = ::waitpid(pid_, &status_, WNOHANG);
        if (n == 0 || (n < 0 && errno == EINTR)) { return false; }
        pid_ = -1;
        if (n < 0) { status_ = -1; }
        return true;
    }

    void cancel() noexcept {
        if (reap()) { return; }
        (void)::kill(pid_, SIGKILL);
        const auto deadline = Clock::now() + 25ms;
        while (!reap() && Clock::now() < deadline) { std::this_thread::sleep_for(1ms); }
    }

    static bool drain(Fd& fd, std::string& output, std::size_t& errors, bool error, std::size_t output_limit) {
        if (fd.get() < 0) { return true; }
        std::array<char, 4096> buffer{};
        for (int i = 0; i < 8; ++i) {
            const auto n = ::read(fd.get(), buffer.data(), buffer.size());
            if (n == 0) { fd.close(); return true; }
            if (n < 0) { return errno == EAGAIN || errno == EINTR; }
            const auto bytes = static_cast<std::size_t>(n);
            if (error) {
                errors += bytes;
                if (errors > stderr_bytes) { return false; }
            } else {
                if (bytes > output_limit - output.size()) { return false; }
                output.append(buffer.data(), bytes);
            }
        }
        return true;
    }

    std::filesystem::path binary_;
    std::string library_environment_;
    std::chrono::milliseconds budget_;
    pid_t pid_{-1};
    int status_{};
};

struct Expression { std::string text; Json json; };
using Rule = std::vector<Expression>;

Expression match(std::string text, Json left, Json right, const char* op = "==") {
    return {std::move(text), {{"match", {{"left", std::move(left)}, {"right", std::move(right)}, {"op", op}}}}};
}

Json meta(const char* key) { return {{"meta", {{"key", key}}}}; }
Json ct(const char* key) { return {{"ct", {{"key", key}}}}; }
Json payload(const char* protocol, const char* field) { return {{"payload", {{"protocol", protocol}, {"field", field}}}}; }

Expression state(const char* name, int value) { return match(std::string("ct state ") + name, ct("state"), value, "in"); }
Expression direction(bool reply) { return match(reply ? "ct direction reply" : "ct direction original", ct("direction"), reply ? 1 : 0); }
Expression ipv4_only() { return match("meta nfproto ipv4", meta("nfproto"), 2); }
Expression verdict(const char* name) { return {name, {{name, nullptr}}}; }

std::string address_text(std::uint32_t address) {
    return std::to_string(address >> 24U) + "." + std::to_string((address >> 16U) & 255U) + "." +
        std::to_string((address >> 8U) & 255U) + "." + std::to_string(address & 255U);
}

Expression prefix(const char* field, FirewallCidr cidr) {
    if (cidr.prefix_length == 0) { return ipv4_only(); }
    auto address = address_text(cidr.network);
    const auto raw = std::string("ip ") + field + " " + address;
    if (cidr.prefix_length == 32) { return match(raw, payload("ip", field), address); }
    return match(raw + "/" + std::to_string(cidr.prefix_length), payload("ip", field),
                 {{"prefix", {{"addr", std::move(address)}, {"len", cidr.prefix_length}}}});
}

Expression transport(FirewallProtocol protocol, const char* field, std::uint16_t number) {
    const auto* name = protocol == FirewallProtocol::tcp ? "tcp" : "udp";
    return match(std::string(name) + " " + field + " " + std::to_string(number), payload(name, field), number);
}

Expression service(FirewallProtocol protocol, std::uint16_t number, bool reply) {
    if (protocol == FirewallProtocol::icmp_echo) {
        return match(reply ? "icmp type echo-reply" : "icmp type echo-request", payload("icmp", "type"), reply ? 0 : 8);
    }
    return transport(protocol, reply ? "sport" : "dport", number);
}

void device(Rule& rule, const FirewallZoneBinding& binding, bool input) {
    const auto* index = input ? "iif" : "oif";
    const auto* name = input ? "iifname" : "oifname";
    rule.push_back(match(std::string(index) + " " + std::to_string(binding.ifindex), meta(index), binding.ifname));
    rule.push_back(match(std::string(name) + " \"" + binding.ifname + "\"", meta(name), binding.ifname));
}

Expression mark_is(std::uint32_t mark) { return match("ct mark " + std::to_string(mark), ct("mark"), mark); }
Expression live_mark() { return match("ct mark @live_marks", ct("mark"), "@live_marks"); }
Expression set_mark(std::uint32_t mark) {
    return {"ct mark set " + std::to_string(mark), {{"mangle", {{"key", ct("mark")}, {"value", mark}}}}};
}

using Tables = std::map<std::string, Json, std::less<>>;

void order_objects(Tables& tables) {
    const auto group = [](const Json& object) {
        const auto member = object.begin();
        const auto& kind = member.key();
        const auto name = member->find(kind == "rule" ? "chain" : "name");
        return std::tuple<std::string_view, std::string_view>{kind,
            name != member->end() ? name->get_ref<const std::string&>() : std::string_view{}};
    };
    for (auto& [name, entries] : tables) {
        (void)name;
        // nft lists declarations separately from rules. Preserve rule order within each chain.
        std::stable_sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) { return group(a) < group(b); });
    }
}

struct Rules {
    std::string text;
    Tables tables;
    std::vector<std::uint32_t> marks;
    bool forwarding{};
};

const FirewallZoneBinding& zone(const CompiledFirewallPolicy& policy, int index) {
    const auto found = std::ranges::find(policy.zones, index, &FirewallZoneBinding::ifindex);
    if (found == policy.zones.end()) { throw std::logic_error("nft_binding"); }
    return *found;
}

void add_verdict(Rule& rule, std::uint32_t mark) {
    rule.push_back(mark_is(mark));
    rule.push_back(live_mark());
    rule.push_back(verdict("accept"));
}

void flow(std::vector<Rule>& original, std::vector<Rule>& reverse, Rule allowed, Rule established, Rule related,
          std::uint32_t mark) {
    auto admitted = allowed;
    admitted.push_back(direction(false));
    admitted.push_back(state("new", 8));
    admitted.push_back(mark_is(0));
    admitted.push_back(set_mark(mark));
    original.push_back(std::move(admitted));
    allowed.push_back(direction(false));
    add_verdict(allowed, mark);
    original.push_back(std::move(allowed));
    established.push_back(direction(true));
    established.push_back(state("established", 2));
    add_verdict(established, mark);
    reverse.push_back(std::move(established));
    related.push_back(direction(true));
    related.push_back(state("related", 4));
    related.push_back(match("ip protocol icmp", payload("ip", "protocol"), 1));
    add_verdict(related, mark);
    reverse.push_back(std::move(related));
}

void table(Rules& rules, const char* family, std::string_view name, const std::string& comment) {
    rules.text += std::string("table ") + family + " " + std::string(name) + " {\ncomment \"" + comment + "\"\n";
    rules.tables[std::string(name)] = Json::array({{{"table", {{"family", family}, {"name", name}, {"comment", comment}}}}});
}

void chain(Rules& rules, const char* family, std::string_view name, const char* hook, const char* type, int priority,
           const char* policy, const std::vector<Rule>& entries) {
    auto& expected = rules.tables.at(std::string(name));
    expected.push_back({{"chain", {{"family", family}, {"table", name}, {"name", hook}, {"type", type},
        {"hook", hook}, {"prio", priority}, {"policy", policy}}}});
    rules.text += std::string("chain ") + hook + " {\ntype " + type + " hook " + hook + " priority " +
        std::to_string(priority) + "; policy " + policy + ";\n";
    for (const auto& entry : entries) {
        auto expr = Json::array();
        for (const auto& part : entry) { rules.text += part.text + " "; expr.push_back(part.json); }
        rules.text += "\n";
        expected.push_back({{"rule", {{"family", family}, {"table", name}, {"chain", hook}, {"expr", std::move(expr)}}}});
    }
    rules.text += "}\n";
}

Rules render(const CompiledFirewallPolicy& policy, const std::string& comment, std::uint32_t& next_mark) {
    Rules rules;
    rules.forwarding = !policy.forwarding.empty() || (policy.vpn && std::ranges::any_of(policy.vpn->acl, [](const auto& rule) {
        return rule.direction == config::VpnDirection::lan_to_peer || rule.direction == config::VpnDirection::peer_to_lan;
    }));
    std::vector<Rule> in, out, forward, nat;
    in.push_back({match("iifname \"lo\"", meta("iifname"), "lo"), verdict("accept")});
    out.push_back({match("oifname \"lo\"", meta("oifname"), "lo"), verdict("accept")});
    const auto new_mark = [&] {
        if (next_mark == std::numeric_limits<std::uint32_t>::max()) { throw std::overflow_error("nft_mark_exhausted"); }
        const auto mark = ++next_mark;
        rules.marks.push_back(mark);
        return mark;
    };
    if (policy.vpn) {
        const auto& vpn = *policy.vpn;
        const auto& lan = zone(policy, vpn.lan_ifindex);
        for (const auto& acl : vpn.acl) {
            using Direction = config::VpnDirection;
            Rule allowed, returned;
            const bool inbound = acl.direction == Direction::gateway_input || acl.direction == Direction::peer_to_lan;
            const bool forwarded = acl.direction == Direction::lan_to_peer || acl.direction == Direction::peer_to_lan;
            device(allowed, vpn.xfrm, inbound);
            device(returned, vpn.xfrm, !inbound);
            if (forwarded) {
                device(allowed, lan, !inbound);
                device(returned, lan, inbound);
            }
            const FirewallCidr source{acl.source.network, acl.source.prefix_length};
            const FirewallCidr destination{acl.destination.network, acl.destination.prefix_length};
            allowed.push_back(prefix("saddr", source));
            allowed.push_back(prefix("daddr", destination));
            returned.push_back(prefix("daddr", source));
            returned.push_back(prefix("saddr", destination));
            const auto protocol = acl.protocol == config::NetworkProtocol::tcp ? FirewallProtocol::tcp :
                acl.protocol == config::NetworkProtocol::udp ? FirewallProtocol::udp : FirewallProtocol::icmp_echo;
            allowed.push_back(service(protocol, acl.destination_port.value_or(0), false));
            returned.push_back(service(protocol, acl.destination_port.value_or(0), true));
            auto& first = forwarded ? forward : (inbound ? in : out);
            auto& reverse = forwarded ? forward : (inbound ? out : in);
            auto related = returned;
            related.pop_back();
            flow(first, reverse, std::move(allowed), std::move(returned), std::move(related), new_mark());
        }
    }
    for (const auto& destination : policy.protected_destinations) {
        out.push_back({prefix("daddr", destination), verdict("drop")});
        forward.push_back({prefix("daddr", destination), verdict("drop")});
    }
    if (policy.ike) {
        const auto& ike = *policy.ike;
        const auto& wan = zone(policy, ike.wan_ifindex);
        for (const bool inbound : {true, false}) {
            Rule endpoints{prefix("saddr", inbound ? ike.peer : ike.local), prefix("daddr", inbound ? ike.local : ike.peer)};
            device(endpoints, wan, inbound);
            auto& target = inbound ? in : out;
            for (const auto port : {std::uint16_t{500}, std::uint16_t{4500}}) {
                auto control = endpoints;
                control.push_back(transport(FirewallProtocol::udp, "sport", port));
                control.push_back(transport(FirewallProtocol::udp, "dport", port));
                control.push_back(verdict("accept"));
                target.push_back(std::move(control));
            }
            endpoints.push_back(match("ip protocol esp", payload("ip", "protocol"), 50));
            endpoints.push_back(verdict("accept"));
            target.push_back(std::move(endpoints));
        }
    }
    if (policy.dhcp_wan_ifindex) {
        const auto& wan = zone(policy, *policy.dhcp_wan_ifindex);
        Rule reply{ipv4_only()}, request{ipv4_only()};
        device(reply, wan, true);
        device(request, wan, false);
        reply.push_back(transport(FirewallProtocol::udp, "sport", 67));
        reply.push_back(transport(FirewallProtocol::udp, "dport", 68));
        request.push_back(transport(FirewallProtocol::udp, "sport", 68));
        request.push_back(transport(FirewallProtocol::udp, "dport", 67));
        reply.push_back(verdict("accept"));
        request.push_back(verdict("accept"));
        in.push_back(std::move(reply));
        out.push_back(std::move(request));
    }
    for (auto* entries : {&in, &out, &forward}) { entries->push_back({state("invalid", 1), verdict("drop")}); }
    for (const auto& entry : policy.local) {
        const auto& link = zone(policy, entry.ifindex);
        const bool input = entry.direction == FirewallDirection::input;
        Rule allowed, returned, related;
        const bool any_peer = entry.endpoint.peer.prefix_length == 0;
        if (any_peer) { allowed.push_back(ipv4_only()); returned.push_back(ipv4_only()); }
        device(allowed, link, input);
        device(returned, link, !input);
        device(related, link, !input);
        if (!any_peer) {
            allowed.push_back(prefix(input ? "saddr" : "daddr", entry.endpoint.peer));
            returned.push_back(prefix(input ? "daddr" : "saddr", entry.endpoint.peer));
        }
        allowed.push_back(service(entry.endpoint.protocol, entry.endpoint.destination_port, false));
        returned.push_back(service(entry.endpoint.protocol, entry.endpoint.destination_port, true));
        flow(input ? in : out, input ? out : in, std::move(allowed), std::move(returned), std::move(related), new_mark());
    }
    for (const auto& entry : policy.forwarding) {
        const auto& lan = zone(policy, entry.lan_ifindex);
        const auto& wan = zone(policy, entry.wan_ifindex);
        Rule allowed, returned, related;
        device(allowed, lan, true);
        device(allowed, wan, false);
        device(returned, wan, true);
        device(returned, lan, false);
        related = returned;
        allowed.push_back(prefix("saddr", entry.source));
        returned.push_back(prefix("daddr", entry.source));
        if (entry.destination.peer.prefix_length != 0) {
            allowed.push_back(prefix("daddr", entry.destination.peer));
            returned.push_back(prefix("saddr", entry.destination.peer));
        }
        allowed.push_back(service(entry.destination.protocol, entry.destination.destination_port, false));
        returned.push_back(service(entry.destination.protocol, entry.destination.destination_port, true));
        const auto mark = new_mark();
        flow(forward, forward, std::move(allowed), std::move(returned), std::move(related), mark);
        if (entry.masquerade) {
            Rule rewrite;
            device(rewrite, wan, false);
            rewrite.push_back(mark_is(mark));
            rewrite.push_back(verdict("masquerade"));
            nat.push_back(std::move(rewrite));
        }
    }
    table(rules, "inet", filter_name, comment);
    rules.text += "set live_marks { type mark; flags timeout; }\n";
    rules.tables.at(std::string(filter_name)).push_back({{"set", {{"family", "inet"}, {"table", filter_name},
        {"name", gate_name}, {"type", "mark"}, {"flags", Json::array({"timeout"})}}}});
    chain(rules, "inet", filter_name, "input", "filter", 0, "drop", in);
    chain(rules, "inet", filter_name, "output", "filter", 0, "drop", out);
    chain(rules, "inet", filter_name, "forward", "filter", 0, "drop", forward);
    rules.text += "}\n";
    table(rules, "ip", nat_name, comment);
    chain(rules, "ip", nat_name, "postrouting", "nat", 100, "accept", nat);
    rules.text += "}\n";
    order_objects(rules.tables);
    return rules;
}

struct Snapshot {
    Tables tables;
    struct GateElement {
        std::chrono::seconds timeout;
        std::optional<std::chrono::seconds> remaining;
    };
    std::map<std::uint32_t, GateElement> gate;
    struct ForeignExtent {
        std::size_t bytes{};
        std::size_t objects{};
    } foreign;
};

constexpr std::size_t readback_objects = 1024;
constexpr std::size_t recovery_objects = 2048;

enum class ReadbackMode { admission, verify, recovery };

std::size_t formatted_bytes(const Json& value) {
    const auto compact = value.dump(-1, ' ', true);
    // Include separator spaces and JSON-C's optional slash escaping.
    return compact.size() + static_cast<std::size_t>(std::ranges::count_if(compact, [](char ch) {
        return ch == ':' || ch == ',' || ch == '/';
    }));
}

bool fits_readback(const Rules& model, Snapshot::ForeignExtent foreign) {
    // Envelope and meta, timed marks, record separators and up to 64-bit kernel handles.
    std::size_t bytes = 256 + foreign.bytes + model.marks.size() * 96;
    std::size_t objects = 1 + foreign.objects;  // metainfo is an array element too.
    for (const auto& table : model.tables) {
        objects += table.second.size();
        for (const auto& item : table.second) { bytes += formatted_bytes(item) + 36; }
    }
    return objects <= readback_objects && bytes <= output_bytes &&
        model.text.size() + delete_tables.size() <= batch_bytes;
}

std::optional<Snapshot> decode(std::string_view bytes, ReadbackMode mode) {
    try {
        const auto callback = [](int depth, Json::parse_event_t, Json&) {
            if (depth > 24) { throw std::domain_error("nft_json_depth"); }
            return true;
        };
        auto document = Json::parse(bytes.begin(), bytes.end(), callback);
        auto& items = document.at("nftables");
        const bool recovery = mode == ReadbackMode::recovery;
        if (!items.is_array() || items.empty() || items.size() > (recovery ? recovery_objects : readback_objects) ||
            items.front().at("metainfo").at("json_schema_version") != 1 ||
            items.front().at("metainfo").at("version") != "1.0.9") { return {}; }
        Snapshot snapshot;
        for (std::size_t i = 1; i < items.size(); ++i) {
            auto& item = items[i];
            if (!item.is_object() || item.size() != 1 || !item.begin()->is_object()) { return {}; }
            const auto member = item.begin();
            auto& value = *member;
            const auto& kind = member.key();
            const auto& name = value.at(kind == "table" ? "name" : "table").get_ref<const std::string&>();
            if (name != filter_name && name != nat_name) {
                if (!recovery && (kind == "flowtable" || (kind == "chain" && value.contains("hook")))) { return {}; }
                if (mode == ReadbackMode::admission) {
                    snapshot.foreign.bytes += formatted_bytes(item) + 2;
                    ++snapshot.foreign.objects;
                }
                continue;
            }
            value.erase("handle");
            if (kind == "set" && name == filter_name && value.at("name") == gate_name && value.contains("elem")) {
                if (!value.at("elem").is_array()) { return {}; }
                for (const auto& entry : value.at("elem")) {
                    const auto& element = entry.at("elem");
                    const auto& val = element.at("val");
                    const auto& timeout = element.at("timeout");
                    if (!val.is_number_unsigned() || !timeout.is_number_unsigned() ||
                        val > std::numeric_limits<std::uint32_t>::max() || timeout > max_gate.count() ||
                        timeout == 0) { return {}; }
                    Snapshot::GateElement timing{std::chrono::seconds(timeout.get<unsigned>()), {}};
                    if (const auto expires = element.find("expires"); expires != element.end()) {
                        if (!expires->is_number_unsigned() || *expires > timeout) { return {}; }
                        timing.remaining = std::chrono::seconds(expires->get<unsigned>());
                    }
                    if (!snapshot.gate.emplace(val.get<std::uint32_t>(), timing).second) { return {}; }
                }
                value.erase("elem");
            }
            auto& table_values = snapshot.tables[name];
            if (table_values.is_null()) { table_values = Json::array(); }
            table_values.push_back(std::move(item));
        }
        order_objects(snapshot.tables);
        return snapshot;
    } catch (const Json::exception&) { return {}; }
      catch (const std::domain_error&) { return {}; }
}

using Sysctl = std::map<std::filesystem::path, bool>;
const std::filesystem::path proc_ipv4 = "/proc/sys/net/ipv4";
const std::filesystem::path ip_forward = proc_ipv4 / "ip_forward";
const std::filesystem::path redirects = proc_ipv4 / "conf/all/accept_redirects";

std::optional<bool> read_flag(const std::filesystem::path& path) {
    const Fd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    std::array<char, 3> value{};
    if (fd.get() < 0 || ::read(fd.get(), value.data(), value.size()) != 2 || value[1] != '\n' ||
        (value[0] != '0' && value[0] != '1')) { return {}; }
    return value[0] == '1';
}

bool write_flag(const std::filesystem::path& path, bool on) {
    const Fd fd(::open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW));
    return fd.get() >= 0 && write_bytes(fd.get(), on ? "1\n" : "0\n");
}

std::optional<Sysctl> read_sysctl() {
    std::error_code ec;
    Sysctl values;
    const auto collect = [&](const auto& path) {
        const auto value = read_flag(path);
        if (!value) { return false; }
        values.emplace(path, *value);
        return true;
    };
    if (!collect(ip_forward) || !collect(redirects)) { return {}; }
    auto it = std::filesystem::directory_iterator(proc_ipv4 / "conf", ec);
    while (!ec && it != std::filesystem::directory_iterator{}) {
        if (values.size() >= 140 || !collect(it->path() / "forwarding")) { return {}; }
        it.increment(ec);
    }
    if (ec || !values.contains(proc_ipv4 / "conf/all/forwarding") ||
        !values.contains(proc_ipv4 / "conf/default/forwarding")) { return {}; }
    return values;
}

bool gate_matches(const Snapshot& observed, const Rules& rules, std::chrono::seconds ttl, dh::BootTime remaining) {
    return observed.gate.size() == rules.marks.size() && std::ranges::all_of(rules.marks, [&](auto mark) {
        const auto found = observed.gate.find(mark);
        if (found == observed.gate.end() || found->second.timeout != ttl || !found->second.remaining) { return false; }
        // nft 1.0.9 lists remaining whole seconds rounded down.
        return std::min(ttl, *found->second.remaining + 1s) <= remaining;
    });
}

std::optional<std::vector<FirewallCidr>> guard_ranges(const Snapshot& snapshot, std::string_view direction = "output") {
    const auto table = snapshot.tables.find(filter_name);
    if (table == snapshot.tables.end()) { return {}; }
    std::vector<FirewallCidr> ranges;
    for (const auto& object : table->second) {
        const auto rule = object.find("rule");
        if (rule == object.end() || rule->at("chain") != direction) { continue; }
        const auto& expressions = rule->at("expr");
        if (!expressions.is_array() || expressions.size() != 2 || expressions[1] != Json{{"drop", nullptr}}) { continue; }
        const auto match = expressions[0].find("match");
        if (match == expressions[0].end() || match->at("op") != "==" ||
            match->at("left") != payload("ip", "daddr")) { continue; }
        const auto& operand = match->at("right");
        const auto& address = operand.is_string() ? operand : operand.at("prefix").at("addr");
        const auto length = operand.is_string() ? 32U : operand.at("prefix").at("len").get<unsigned>();
        const auto bytes = dh::ip(address.get_ref<const std::string&>());
        if (!bytes || length == 0 || length > 32) { return {}; }
        std::uint32_t network{};
        for (const auto byte : *bytes) { network = (network << 8U) | byte; }
        if ((network & (UINT32_MAX << (32U - length))) != network) { return {}; }
        ranges.push_back({network, static_cast<std::uint8_t>(length)});
    }
    return ranges;
}

std::string flush_gate() { return "flush set inet sbk_nt03_filter live_marks\n"; }

std::string activate_gate(std::span<const std::uint32_t> marks, std::chrono::seconds ttl) {
    std::string batch = flush_gate() + "add element inet sbk_nt03_filter live_marks { ";
    std::string_view separator;
    for (auto mark : marks) {
        batch += separator;
        batch += std::to_string(mark) + " timeout " + std::to_string(ttl.count()) + "s";
        separator = ", ";
    }
    return batch + " }\n";
}

std::uint32_t seed_mark() {
    std::uint32_t seed{};
    // Do not restart the mark sequence at zero in a namespace with residual conntrack entries.
    if (::getrandom(&seed, sizeof(seed), GRND_NONBLOCK) != static_cast<ssize_t>(sizeof(seed))) {
        throw std::runtime_error("firewall_mark_entropy");
    }
    return seed >> 1U;
}

}  // namespace

std::optional<FirewallGateTiming> firewall_gate_timing(dh::BootTime remaining) noexcept {
    if (remaining < 1s + gate_slack) { return {}; }
    const auto ttl = std::min(max_gate, std::chrono::duration_cast<std::chrono::seconds>(remaining - gate_slack));
    return FirewallGateTiming{ttl, remaining - ttl - gate_write_slack};
}

struct NftablesLab::Impl {
    Impl(const LabNamespace& value, const FirewallLabConfig& config)
        : Impl(value, config.binary, config.library_directory) { input = load(config); }

    Impl(const LabNamespace& value, const std::filesystem::path& binary, const std::filesystem::path& library_directory,
         std::string_view xfrm_link = {})
        : scope(value), process(binary, library_directory, xfrm_link.empty() ? child_budget : ipsec_child_budget),
          comment("sbk-nt03:" + value.tag),
          dynamic_forwarding(xfrm_link.empty() ? std::filesystem::path{} : proc_ipv4 / "conf" / xfrm_link / "forwarding"),
          mark(seed_mark()) {
        if (!binary.is_absolute() || (!library_directory.empty() && (!library_directory.is_absolute() ||
            library_directory.string().find(':') != std::string::npos))) { throw std::runtime_error("firewall_fixture_scope"); }
    }

    static FirewallPolicy load(const FirewallLabConfig& config) {
        if (!config.policy.is_absolute()) { throw std::runtime_error("firewall_fixture_scope"); }
        const auto bytes = platform::read_regular_file(config.policy, firewall_policy_max_bytes);
        if (!bytes.successful()) { throw std::runtime_error("firewall_fixture_read"); }
        auto result = FirewallPolicy::parse(bytes.bytes);
        if (auto* policy = std::get_if<FirewallPolicy>(&result)) { return std::move(*policy); }
        throw std::runtime_error("firewall_fixture_policy");
    }

    std::optional<Snapshot> observe(const OperationWindow& window, ReadbackMode mode,
                                    FirewallCheck* failure = nullptr) {
        if (failure) { *failure = FirewallCheck::unavailable; }
        if (!window.live()) { return {}; }
        if (!scope_valid(scope)) {
            if (failure) { *failure = FirewallCheck::mismatch; }
            return {};
        }
        const auto bytes = process.run(false, {}, window, mode == ReadbackMode::recovery ? recovery_bytes : output_bytes);
        if (!bytes) { return {}; }
        auto snapshot = decode(*bytes, mode);
        if (failure && !snapshot) { *failure = FirewallCheck::mismatch; }
        return snapshot;
    }

    bool command(std::string_view batch, const OperationWindow& window) {
        return window.live() && scope_valid(scope) && process.run(true, batch, window).has_value();
    }

    bool synchronize(const Snapshot& observed) {
        static const Tables empty;
        // An operation may have committed after its ACK was lost. Reconcile only exact known shapes.
        if (pending && observed.tables == pending->tables) { current = std::move(pending); pending.reset(); }
        else if (remove_pending && observed.tables.empty()) { current.reset(); remove_pending = false; }
        if (observed.tables != (current ? current->tables : empty)) { return false; }
        pending.reset();
        remove_pending = false;
        if (!current) { return observed.gate.empty(); }
        return std::ranges::all_of(observed.gate, [&](const auto& member) {
            return std::ranges::binary_search(current->marks, member.first);
        });
    }

    FirewallCheck preflight(const OperationWindow& window, ReadbackMode mode) {
        FirewallCheck failure;
        const auto observed = observe(window, mode, &failure);
        if (!observed) { return failure; }
        if (!synchronize(*observed) || !scope_valid(scope)) { return FirewallCheck::mismatch; }
        const auto system = read_sysctl();
        if (!system || !window.live()) { return FirewallCheck::unavailable; }
        if (!baseline) {
            if (current || std::ranges::any_of(*system, [](const auto& entry) { return entry.first != redirects && entry.second; })) {
                return FirewallCheck::mismatch;
            }
            baseline = *system;
        }
        if (mode == ReadbackMode::admission) { foreign = observed->foreign; }
        return system_matches(*system, forwarding) ? FirewallCheck::ok : FirewallCheck::mismatch;
    }

    bool system_matches(const Sysctl& actual, bool forward) const {
        if (!baseline || actual.size() - actual.contains(dynamic_forwarding) !=
            baseline->size() - baseline->contains(dynamic_forwarding)) { return false; }
        return std::ranges::all_of(actual, [&](const auto& value) {
            if (value.first == dynamic_forwarding) { return value.second == forward; }
            auto prior = baseline->find(value.first);
            return prior != baseline->end() && value.second ==
                (value.first == redirects ? !forward && prior->second : forward);
        });
    }

    FirewallCheck set_forward(bool on, const OperationWindow& window) {
        if (!baseline || !scope_valid(scope)) { return FirewallCheck::mismatch; }
        if (!window.live()) { return FirewallCheck::unavailable; }
        const auto present = read_flag(ip_forward);
        if (!present || (*present != on && !write_flag(ip_forward, on))) { return FirewallCheck::unavailable; }
        if (!on) {
            const auto redirect = read_flag(redirects);
            if (!redirect || (*redirect != baseline->at(redirects) && !write_flag(redirects, baseline->at(redirects)))) {
                return FirewallCheck::unavailable;
            }
        }
        const auto verified = read_sysctl();
        if (!verified || !window.live()) { return FirewallCheck::unavailable; }
        if (!system_matches(*verified, on)) { return FirewallCheck::mismatch; }
        forwarding = on;
        return FirewallCheck::ok;
    }

    void clear_gate_clock() noexcept {
        expiry = dh::BootTime{};
        authority_expiry = dh::BootTime{};
        gate_ttl = {};
        due = Clock::time_point::max();
    }

    bool replace(Rules&& model, const OperationWindow& window) {
        const auto observed = observe(window, ReadbackMode::admission);
        if (!observed || !synchronize(*observed) || !fits_readback(model, observed->foreign)) { return false; }
        std::string batch(current ? delete_tables : std::string_view{});
        batch += model.text;
        pending = std::move(model);
        auto expected = &pending->tables;
        clear_gate_clock();
        if (!command(batch, window)) { return false; }
        const auto confirmed = observe(window, ReadbackMode::verify);
        const bool verified = confirmed && confirmed->tables == *expected && confirmed->gate.empty();
        return verified && synchronize(*confirmed) && window.live();
    }

    FirewallCheck activate(std::optional<dh::BootTime> lease, const OperationWindow& window, bool provisional) {
        if (!current) { return FirewallCheck::mismatch; }
        if (current->marks.empty()) {
            const auto checked = verify(window, false);
            if (checked == FirewallCheck::ok) { due = Clock::now() + refresh_interval; }
            return checked;
        }
        const auto write_start = Clock::now();
        const auto boot = dh::now();
        const auto now = Clock::now();
        if (!boot || !window.live()) { return FirewallCheck::unavailable; }
        auto cap = window.deadline;
        if (window.lease_until) { cap = std::min(cap, window.lease_until->load()); }
        // Leases carried by apply windows constrain the candidate. A maintenance window
        // is just an I/O bound and does not grant or revoke the committed authorization.
        auto remaining = std::chrono::duration_cast<dh::BootTime>(max_gate + ipsec_child_budget + gate_write_slack);
        if (provisional) { remaining = std::min(remaining, cap - now); }
        if (lease) { remaining = std::min(remaining, *lease - *boot); }
        const auto timing = firewall_gate_timing(remaining);
        if (!timing) { return FirewallCheck::unavailable; }
        auto write_window = window;
        write_window.deadline = std::min(window.deadline, write_start + timing->write_budget);
        clear_gate_clock();
        const auto written = command(activate_gate(current->marks, timing->ttl), write_window);
        const auto ack_at = written ? dh::now() : std::nullopt;
        if (!ack_at || *ack_at < *boot || *ack_at - *boot > remaining - timing->ttl) {
            (void)command(flush_gate(), window);
            return FirewallCheck::unavailable;
        }
        expiry = *boot + timing->ttl;
        authority_expiry = *boot + remaining;
        gate_ttl = timing->ttl;
        due = Clock::now() + refresh_interval;
        const auto verified = verify(window, true);
        if (verified != FirewallCheck::ok) {
            clear_gate_clock();
            (void)command(flush_gate(), window);
        }
        return verified;
    }

    FirewallCheck verify(const OperationWindow& window, bool active_gate, ReadbackMode mode = ReadbackMode::verify) {
        FirewallCheck failure;
        const auto observed = observe(window, mode, &failure);
        if (!observed) { return failure; }
        if (!synchronize(*observed) || !current) { return FirewallCheck::mismatch; }
        const auto system = read_sysctl();
        if (!system || !window.live()) { return FirewallCheck::unavailable; }
        if (!system_matches(*system, forwarding)) { return FirewallCheck::mismatch; }
        if (!active_gate || current->marks.empty()) {
            return observed->gate.empty() ? FirewallCheck::ok : FirewallCheck::mismatch;
        }
        const auto boot = dh::now();
        if (!boot || *boot >= expiry) { return FirewallCheck::unavailable; }
        return gate_matches(*observed, *current, gate_ttl, authority_expiry - *boot) ? FirewallCheck::ok : FirewallCheck::mismatch;
    }

    LabNamespace scope;
    NftProcess process;
    std::string comment;
    std::filesystem::path dynamic_forwarding;
    std::optional<FirewallPolicy> input;
    std::optional<Rules> current, pending;
    std::optional<Sysctl> baseline;
    Snapshot::ForeignExtent foreign;
    std::uint32_t mark{};
    bool forwarding{}, remove_pending{};
    Clock::time_point due{Clock::time_point::max()};
    dh::BootTime expiry{}, authority_expiry{};
    std::chrono::seconds gate_ttl{};
};

NftablesLab::NftablesLab(const LabNamespace& scope, const FirewallLabConfig& config)
    : impl_(std::make_unique<Impl>(scope, config)) {}
NftablesLab::NftablesLab(const LabNamespace& scope, const std::filesystem::path& executable,
                         const std::filesystem::path& library_directory, std::string_view xfrm_link)
    : impl_(std::make_unique<Impl>(scope, executable, library_directory, xfrm_link)) {}
NftablesLab::~NftablesLab() = default;
const FirewallPolicy& NftablesLab::policy() const noexcept { return *impl_->input; }
bool NftablesLab::preflight(const OperationWindow& w) {
    return impl_->preflight(w, ReadbackMode::admission) == FirewallCheck::ok;
}
bool NftablesLab::fits(const CompiledFirewallPolicy& policy) const {
    auto next_mark = impl_->mark;
    return fits_readback(render(policy, impl_->comment, next_mark), impl_->foreign);
}
bool NftablesLab::stage(const CompiledFirewallPolicy& policy, const OperationWindow& w) {
    auto& state = *impl_;
    auto model = render(policy, state.comment, state.mark);
    // Retrying or handing over the identical closed IPsec guard needs only
    // readback. Do not replace it or generate a new gate on this path.
    if (!state.dynamic_forwarding.empty() && state.current && !state.pending && !state.forwarding &&
        state.current->tables == model.tables && state.verify(w, false, ReadbackMode::admission) == FirewallCheck::ok) {
        return true;
    }
    return state.replace(std::move(model), w) && state.set_forward(false, w) == FirewallCheck::ok;
}
std::optional<std::vector<FirewallCidr>> NftablesLab::adopt_closed_guard(const OperationWindow& w) {
    auto& state = *impl_;
    if (has_rules() || state.dynamic_forwarding.empty()) { return {}; }
    const auto observed = state.observe(w, ReadbackMode::admission);
    if (!observed || !observed->gate.empty()) { return {}; }
    CompiledFirewallPolicy policy;
    try {
        auto ranges = guard_ranges(*observed);
        if (!ranges || !protected_prefix_union(*ranges, {})) { return {}; }
        policy.protected_destinations = std::move(*ranges);
    } catch (const Json::exception&) { return {}; }
    auto expected = render(policy, state.comment, state.mark);
    if (observed->tables != expected.tables) { return {}; }
    const auto system = read_sysctl();
    if (!system || !w.live() || std::ranges::any_of(*system, [](const auto& entry) {
            return entry.first != redirects && entry.second;
        })) { return {}; }
    state.baseline = *system;
    state.foreign = observed->foreign;
    state.current = std::move(expected);
    return std::move(policy.protected_destinations);
}
bool NftablesLab::contain_crashed_owner(const OperationWindow& w) {
    auto& state = *impl_;
    if (has_rules() || state.dynamic_forwarding.empty()) { return false; }
    const auto prior = state.observe(w, ReadbackMode::admission);
    if (!prior || prior->tables.size() != 2) { return false; }
    Rules replacement;
    const auto owns_table = [&](std::string_view family, std::string_view name) {
        const auto found = prior->tables.find(std::string(name));
        const Json marker{{"table", {{"family", family}, {"name", name}, {"comment", state.comment}}}};
        return found != prior->tables.end() && std::ranges::count(found->second, marker) == 1;
    };
    try {
        if (!owns_table("inet", filter_name) || !owns_table("ip", nat_name)) { return false; }
        auto output = guard_ranges(*prior);
        auto forward = guard_ranges(*prior, "forward");
        if (!output || !forward || output->empty()) { return false; }
        std::ranges::sort(*output);
        std::ranges::sort(*forward);
        if (*output != *forward || protected_prefix_union(*output, {}) != output) { return false; }
        CompiledFirewallPolicy guard;
        guard.protected_destinations = std::move(*output);
        replacement = render(guard, state.comment, state.mark);
    } catch (const Json::exception&) { return false; }
    if (!fits_readback(replacement, prior->foreign)) { return false; }
    auto system = read_sysctl();
    if (!system) { return false; }
    state.baseline = std::move(system);
    // Only install a drop-only replacement. The old model is never eligible for refresh.
    const auto batch = std::string(delete_tables) + replacement.text;
    (void)state.command(batch, w);
    state.pending = std::move(replacement);
    const auto after = state.observe(w, ReadbackMode::admission);
    if (!after || !after->gate.empty() || after->tables != state.pending->tables || !state.synchronize(*after)) {
        return false;
    }
    return state.set_forward(false, w) == FirewallCheck::ok && verify(w, false);
}
bool NftablesLab::install(const CompiledFirewallPolicy& policy, std::optional<dh::BootTime> lease, const OperationWindow& w,
                          bool provisional, const std::function<bool()>& after_replace) {
    auto& state = *impl_;
    return state.replace(render(policy, state.comment, state.mark), w) &&
        (!after_replace || after_replace()) &&
        state.set_forward(state.current->forwarding, w) == FirewallCheck::ok &&
        state.activate(lease, w, provisional) == FirewallCheck::ok;
}
FirewallCheck NftablesLab::close(const OperationWindow& w) {
    auto& state = *impl_;
    state.clear_gate_clock();
    if (!has_rules()) { return FirewallCheck::ok; }
    FirewallCheck checked;
    const auto current = state.observe(w, ReadbackMode::recovery, &checked);
    if (current) { checked = state.synchronize(*current) ? FirewallCheck::ok : FirewallCheck::mismatch; }
    bool acknowledged = true;
    if (checked == FirewallCheck::ok && !current->gate.empty()) {
        // A fresh readback below also reconciles a flush whose ACK was lost.
        acknowledged = state.command(flush_gate(), w);
    }
    const auto stopped = state.set_forward(false, w);
    if (checked != FirewallCheck::ok) { return checked; }
    if (stopped != FirewallCheck::ok) { return stopped; }
    if (!state.current || current->gate.empty()) { return FirewallCheck::ok; }
    const auto verified = state.verify(w, false, ReadbackMode::recovery);
    return !acknowledged && verified != FirewallCheck::ok ? FirewallCheck::unavailable : verified;
}
bool NftablesLab::remove_closed(const OperationWindow& w) {
    auto& state = *impl_;
    if (!has_rules()) { return true; }
    const auto observed = state.observe(w, ReadbackMode::recovery);
    if (!observed || !state.synchronize(*observed) || !observed->gate.empty()) { return false; }
    if (!state.current) { return !has_rules(); }
    const auto system = read_sysctl();
    if (!system || !state.system_matches(*system, false) || !w.live()) { return false; }
    state.remove_pending = true;
    // ACK loss need not prevent cleanup if a fresh snapshot proves removal.
    (void)state.command(delete_tables, w);
    const auto verified = state.observe(w, ReadbackMode::recovery);
    return verified && state.synchronize(*verified) && !has_rules();
}
bool NftablesLab::verify(const OperationWindow& w, bool active) { return impl_->verify(w, active) == FirewallCheck::ok; }
FirewallCheck NftablesLab::refresh(std::optional<dh::BootTime> lease, const OperationWindow& w) {
    auto& state = *impl_;
    const auto checked = state.preflight(w, ReadbackMode::verify);
    if (checked != FirewallCheck::ok) { return checked; }
    if (!state.current) { return FirewallCheck::mismatch; }
    if (state.forwarding != state.current->forwarding) {
        const auto changed = state.set_forward(state.current->forwarding, w);
        if (changed != FirewallCheck::ok) { return changed; }
    }
    if (state.current->marks.empty()) {
        state.due = Clock::now() + refresh_interval;
        return FirewallCheck::ok;
    }
    return state.activate(lease, w, false);
}
bool NftablesLab::has_rules() const noexcept { return impl_->current.has_value() || impl_->pending.has_value(); }
Clock::time_point NftablesLab::refresh_due() const noexcept { return impl_->due; }
dh::BootTime NftablesLab::report_cutoff() const noexcept {
    const auto& state = *impl_;
    if (state.current && state.current->marks.empty()) { return dh::BootTime::max(); }
    return state.expiry - report_slack;
}

}  // namespace sbk::edge::net_agent

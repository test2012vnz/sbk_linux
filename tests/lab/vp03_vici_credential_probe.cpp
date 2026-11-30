#include <sbk_edge/platform/linux/durable_files.hpp>
#include <sbk_edge/platform/linux/vici_lab.hpp>
#include <sbk_edge/platform/linux/vici_lab_reply.hpp>
#include <sbk_edge/vpn/credential_store.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/prctl.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace sbk::edge;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using platform::linux_net::ViciLab;
using Json = nlohmann::json;

constexpr std::size_t min_rsa_probe_bytes = 1025;

bool fixture_root(const std::filesystem::path& root) {
    const auto* mode = std::getenv("SBK_VP03_CREDENTIAL_LAB");
    const auto directory = root.filename().string();
    constexpr std::string_view prefix = "sbk-vp01-guest.";
    return mode && std::string_view(mode) == "1" && ::geteuid() == 0 &&
           root.parent_path() == "/tmp" && directory.starts_with(prefix) &&
           directory.size() == prefix.size() + 8;
}

int fail(std::string_view phase) {
    std::cerr << "VP03 probe failed " << phase << '\n';
    return 1;
}

auto operation_window(Clock::duration duration = 4s) {
    return [deadline = Clock::now() + duration] { return Clock::now() < deadline; };
}

std::optional<std::vector<platform::linux_net::ViciKeyId>> key_ids(ViciLab& client) {
    const auto reply = client.list_private_keys(operation_window());
    if (!reply.ok() || reply.key_count > reply.key_ids.size()) {
        return std::nullopt;
    }
    return std::vector<platform::linux_net::ViciKeyId>(
        reply.key_ids.begin(), reply.key_ids.begin() + static_cast<std::ptrdiff_t>(reply.key_count));
}

int cycle(ViciLab& client, const std::filesystem::path& root) {
    const auto baseline = key_ids(client);
    if (!baseline || baseline->size() != 1) {
        return fail("baseline-inventory");
    }
    auto storage = platform::linux::open_durable_files(root);
    if (!storage.ok()) {
        return fail("fixture-root");
    }
    vpn::CredentialKeyBuffer key;
    const auto read = storage.files->read_into("vp03-probe.key.der",
        key.buffer().first(vpn::CredentialLimits::private_key_bytes));
    const auto cert = storage.files->read("vp03-probe.crt.der", vpn::CredentialLimits::certificate_bytes);
    const auto authority = storage.files->read("ca.crt", vpn::CredentialLimits::certificate_bytes);
    if (!read.ok() || read.bytes < min_rsa_probe_bytes || !cert.ok() || cert.bytes.empty() ||
        !authority.ok() || authority.bytes.empty()) {
        return fail("fixture-input");
    }
    const std::span<const char> key_view(key.buffer().data(), read.bytes);
    const std::array<std::string_view, 1> issuer_anchors{authority.bytes};
    const vpn::CredentialMaterialView candidate{cert.bytes,
        std::string_view(key_view.data(), key_view.size()), {}};
    const auto trusted_utc = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const vpn::CredentialValidationPolicy policy{issuer_anchors, "vp03-gateway.local", trusted_utc};

    auto store_files = platform::linux::open_durable_files(root / "vpn-store");
    if (!store_files.ok()) {
        return fail("credential-store-root");
    }
    auto opened = vpn::CredentialStore::open(std::move(store_files.files));
    if (!opened.store) {
        return fail("credential-store-open");
    }
    const auto* snapshot = opened.store->inspect();
    if (!snapshot || snapshot->revision != 0 || !opened.store->initialize(0).ok()) {
        return fail("credential-store-init");
    }
    snapshot = opened.store->inspect();
    if (!snapshot || !opened.store->stage(snapshot->revision, "vp03-gateway", "vp03-hub-ca",
                                           candidate, policy).ok()) {
        return fail("credential-store-stage");
    }
    snapshot = opened.store->inspect();
    if (!snapshot || !snapshot->staged) {
        return fail("credential-store-snapshot");
    }
    const auto generation = snapshot->staged->generation;
    const auto stored = opened.store->read_staged(generation, "vp03-gateway", "vp03-hub-ca");
    if (!stored.ok() || !stored.material || stored.material->private_key_view().size() != read.bytes ||
        !std::equal(stored.material->private_key_view().begin(), stored.material->private_key_view().end(),
                    key_view.begin())) {
        return fail("credential-store-readback");
    }
    const auto first = client.load_private_key(platform::linux_net::ViciKeyAlgorithm::rsa,
        stored.material->private_key_view(), operation_window());
    if (!first.ok() || first.key_count != 1 ||
        std::binary_search(baseline->begin(), baseline->end(), first.key_ids[0])) {
        return fail("key-import");
    }
    const auto first_id = first.key_ids[0];
    auto expected = *baseline;
    expected.push_back(first_id);
    std::sort(expected.begin(), expected.end());
    const auto repeated = client.load_private_key(platform::linux_net::ViciKeyAlgorithm::rsa,
        stored.material->private_key_view(), operation_window());
    if (key_ids(client) != expected || !repeated.ok() || repeated.key_count != 1 ||
        repeated.key_ids[0] != first_id || key_ids(client) != expected) {
        return fail("repeat-import-inventory");
    }

    const auto loaded = client.load_certificate(platform::linux_net::ViciCertificateKind::leaf,
        std::span<const char>(stored.material->leaf_certificate.data(),
                              stored.material->leaf_certificate.size()), operation_window());
    if (!loaded.ok()) {
        return fail("certificate-import");
    }
    const auto unload = client.unload_private_key(first_id, operation_window());
    if (!unload.ok() || key_ids(client) != baseline) {
        return fail("owned-key-unload");
    }
    const auto gone = client.unload_private_key(first_id, operation_window());
    if (gone.status != platform::linux_net::ViciCredentialStatus::rejected || key_ids(client) != baseline) {
        return fail("already-absent-unload");
    }
    std::cout << "VP03 store generation " << generation << " RSA DER bytes=" << read.bytes
              << "; key inventory 1 -> 2 -> 2 -> 1, repeated unload rejected\n";
    return 0;
}

int epoch(ViciLab& client, const std::filesystem::path& root) {
    const auto connection_epoch = client.epoch();
    const auto daemon_epoch = client.peer_epoch();
    const auto initial = key_ids(client);
    if (connection_epoch == 0 || daemon_epoch == 0 || !initial || initial->size() != 1) {
        return fail("epoch-baseline");
    }
    std::cout << "VP03 epoch watcher ready\n" << std::flush;
    const auto wait = operation_window(24s);
    while (wait() && !std::filesystem::exists(root / "vp03-resume")) {
        std::this_thread::sleep_for(25ms);
    }
    if (!wait() || client.peer_epoch() != 0) {
        return fail("old-daemon-fence");
    }
    client.disconnect();
    if (!client.connect(operation_window()) || client.epoch() != connection_epoch + 1 ||
        client.peer_epoch() != daemon_epoch + 1) {
        return fail("new-daemon-epoch");
    }
    const auto keys = key_ids(client);
    const auto conns = client.request("get-conns", Json::object(), operation_window());
    if (!keys || !keys->empty() || !conns || !conns->response.contains("conns") ||
        !conns->response.at("conns").is_array() || !conns->response.at("conns").empty()) {
        return fail("new-daemon-inventory");
    }
    std::cout << "VP03 old daemon fenced, new epoch has empty VICI inventory\n";
    return 0;
}

int run(int argc, const char* const argv[]) {
    if (argc != 3 || (::prctl(PR_SET_DUMPABLE, 0L, 0L, 0L, 0L) != 0)) {
        return fail("admission");
    }
    const std::string_view action = argv[1];
    const std::filesystem::path root = argv[2];
    const auto current = platform::linux_net::current_namespace();
    const auto initial = platform::linux_net::init_namespace();
    if ((action != "cycle" && action != "epoch") || !fixture_root(root) ||
        !current || !initial || current == initial) {
        return fail("fixture-admission");
    }
    ViciLab client(*current, root / "site/run/charon.vici");
    if (!client.connect(operation_window())) {
        return fail("socket-admission");
    }
    return action == "cycle" ? cycle(client, root) : epoch(client, root);
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        return run(argc, argv);
    } catch (const std::exception&) {
        return fail("exception");
    }
}

#include "boot_effect_recovery.hpp"
#include "rauc_effect_peer.hpp"
#include "rauc_install_policy.hpp"
#include "rauc_install_support.hpp"
#include "rauc_candidate_reader.hpp"
#include <charconv>
#include <grp.h>
#include <memory>
#include <sstream>
#include <linux/blkpg.h>
#include <linux/capability.h>
#include <linux/fs.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/un.h>

namespace {
using namespace sbk::edge::boot_effect_lab;
namespace peer = sbk::edge::rauc_effect_peer;
namespace record = sbk::edge::boot_effect_record;

using sbk::edge::rauc_install_support::device_hash;
namespace candidate = sbk::edge::candidate_reader_lab;
namespace candidate_wire = sbk::edge::candidate_reader_wire;
int mount_command(const std::string& operation,const std::string& which) {
    Clock clock; const auto q=candidate_wire::read_request(6); candidate_wire::live(q,clock);
    auto log=high(::open((peer::directory(operation)+"/reader-"+which+"-rauc.log").c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
    auto parent=high(static_cast<int>(::syscall(SYS_pidfd_open,::getpid(),0))); SpawnActions actions;
    need(!::posix_spawn_file_actions_adddup2(&actions.actions,log.get(),1) && !::posix_spawn_file_actions_adddup2(&actions.actions,log.get(),2) &&
        !::posix_spawn_file_actions_adddup2(&actions.actions,parent.get(),9),"candidate mount descriptors");
    for (int fd=3;fd<9;++fd) { need(!::posix_spawn_file_actions_addclose(&actions.actions,fd),"candidate mount close privileged fd"); }
    need(!::posix_spawn_file_actions_addclosefrom_np(&actions.actions,10),"candidate mount closefrom");
    const auto role="mount-"+which, number=std::to_string(::getpid()); char name[]="rauc-install-lab", fixed[]="role", path[]="PATH=/bin", libs[]="LD_LIBRARY_PATH=/lib";
    char* argv[]{name,fixed,const_cast<char*>(role.c_str()),const_cast<char*>(operation.c_str()),const_cast<char*>(number.c_str()),nullptr}; char* env[]{path,libs,nullptr};
    Child child; need(!::posix_spawn(&child.pid,"/bin/rauc-install-lab",&actions.actions,&actions.attributes,argv,env),"candidate fixed mount role spawn");
    for (;;) {
        int status{}; const auto done=::waitpid(child.pid,&status,WNOHANG);
        if (done==child.pid) { child.pid=-1; candidate_wire::live(q,clock); return WIFEXITED(status) ? WEXITSTATUS(status) : 128; }
        need(done==0 || (done<0 && errno==EINTR),"candidate mount role wait"); candidate_wire::live(q,clock); std::this_thread::sleep_for(5ms);
    }
}
void role_main(int argc, char** argv) {
    need(argc == 5 && std::string_view(argv[1]) == "role", "fixed role arguments"); const std::string role = argv[2], op = argv[3];
    const bool reader=role.starts_with("reader-") && candidate_wire::selector(role.substr(7));
    const bool mounted=role.starts_with("mount-") && candidate_wire::selector(role.substr(6));
    need(record::hex(op, 32) && (role == "dbus" || role == "service" || role == "status" || role == "badca" || role == "tampered" || role == "install" || reader || mounted), "fixed role");
    pid_t parent{}; const std::string_view number = argv[4]; const auto parsed = std::from_chars(number.data(), number.data() + number.size(), parent);
    need(parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() && parent > 1 && ::getppid() == parent, "role parent");
    pollfd alive{9, POLLIN, 0}; need(::poll(&alive, 1, 0) == 0 && !::prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0) && ::getppid() == parent, "role parent lifetime");
    std::array<char,32> parent_link{}; need(::readlink("/proc/self/fd/9",parent_link.data(),parent_link.size())==18 && std::string_view(parent_link.data(),18)=="anon_inode:[pidfd]","role parent descriptor type");
    if (!mounted) { need(::setsid() > 0 && !::setgroups(0, nullptr), "role session"); }
    else { need(::getsid(0)==::getsid(parent) && ::getgroups(0,nullptr)==0,"nested candidate mount session"); }
    if (role == "service" || reader) { need(!::unshare(CLONE_NEWNS) && !::mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr), "installer mount namespace"); }
    const std::uint64_t mask = (role == "service" || reader || mounted) ? ((1ULL << CAP_SYS_ADMIN) | (1ULL << CAP_MKNOD) | (1ULL << CAP_DAC_OVERRIDE) | (1ULL << CAP_CHOWN) | (1ULL << CAP_FOWNER)) : 0;
    for (unsigned bit = 0; bit <= CAP_LAST_CAP; ++bit) {
        if (mounted) { need(::prctl(PR_CAPBSET_READ,bit,0,0,0)==static_cast<int>((mask>>bit)&1U),"nested candidate bounding set"); }
        else if (!(mask & (1ULL << bit))) { need(!::prctl(PR_CAPBSET_DROP, bit, 0, 0, 0), "role bounding capabilities"); }
    }
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0}; std::array<__user_cap_data_struct, 2> capabilities{};
    capabilities[0].effective = capabilities[0].permitted = static_cast<std::uint32_t>(mask); capabilities[1].effective = capabilities[1].permitted = static_cast<std::uint32_t>(mask >> 32U);
    need(!::syscall(SYS_capset, &header, capabilities.data()) && !::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) && !::clearenv(), "role capabilities/environment");
    const rlimit output_limit{1024 * 1024, 1024 * 1024}; need(!::setrlimit(RLIMIT_FSIZE, &output_limit), "role output cap");
    const auto directory = peer::directory(op), config = "--conf=" + directory + "/system.conf", bus = "unix:path=" + directory + "/bus.sock";
    need(!::setenv("PATH", "/bin", 1) && !::setenv("LD_LIBRARY_PATH", "/lib", 1) && !::setenv("LANG", "C", 1) && !::setenv("TMPDIR", "/run", 1) && !::setenv("DBUS_SYSTEM_BUS_ADDRESS", bus.c_str(), 1), "role environment");
    if (reader) { const auto which=role.substr(7); candidate::inspect(op,which,[&] { return mount_command(op,which); }); return; }
    if (mounted) {
        const auto which=role.substr(6), prefix="--mount="+directory+"/reader-"+which, bundle="/bundle/"+which+".raucb";
        ::execl("/bin/rauc","rauc",config.c_str(),prefix.c_str(),"mount",bundle.c_str(),static_cast<char*>(nullptr)); throw std::runtime_error("candidate RAUC mount exec");
    }
    if (role == "dbus") { const auto file = "--config-file=" + directory + "/dbus.conf"; ::execl("/bin/dbus-daemon", "dbus-daemon", "--nofork", "--nopidfile", file.c_str(), static_cast<char*>(nullptr)); }
    else if (role == "service") { ::execl("/bin/rauc", "rauc", config.c_str(), "service", static_cast<char*>(nullptr)); }
    else if (role == "status") { ::execl("/bin/rauc", "rauc", config.c_str(), "status", "--output-format=json", static_cast<char*>(nullptr)); }
    else { const auto bundle = "/bundle/" + (role == "install" ? std::string("valid") : role) + ".raucb"; ::execl("/bin/rauc", "rauc", config.c_str(), "install", bundle.c_str(), static_cast<char*>(nullptr)); }
    throw std::runtime_error("fixed role exec");
}

void stop(Child& child) {
    if (child.pid <= 0) { return; } const auto group = child.pid;
    (void)::kill(-group, SIGTERM); (void)::kill(group, SIGTERM); const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (::kill(-group, 0) == 0 || errno != ESRCH) {
        int status{}; const auto reaped = ::waitpid(-group, &status, WNOHANG); if (reaped == child.pid) { child.pid = -1; }
        if (std::chrono::steady_clock::now() + 2s >= deadline) { (void)::kill(-group, SIGKILL); }
        need(std::chrono::steady_clock::now() < deadline, "installer group not quiesced"); std::this_thread::sleep_for(5ms);
    }
    if (child.pid > 0) { (void)reap(child.pid); child.pid = -1; }
}
class Installer {
public:
    explicit Installer(int lease, const std::string& compatible) : lease_(lease), policy_(sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json")) {
        std::array<unsigned char, 16> nonce{}; need(RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) == 1, "install nonce"); op_ = hs(nonce); root_ = peer::directory(op_);
        need((!::mkdir("/run/rauc-gate", 0700) || errno == EEXIST) && !::mkdir(root_.c_str(), 0700) && !::mkdir((root_ + "/data").c_str(), 0700) && !::mkdir("/run/rauc-mount", 0700), "install directory");
        file("backend.sh", "#!/bin/sh\nexec /bin/rauc-boot-client-lab " + op_ + " \"$@\"\n", 0500);
        file("system.conf", "[system]\ncompatible=" + compatible + "\nbootloader=custom\nbundle-formats=verity\nmountprefix=/run/rauc-mount\ndata-directory=" + root_ + "/data\nstatusfile=" + root_ + "/data/status.raucs\nactivate-installed=false\n"
            "[keyring]\npath=/etc/rauc/lab-ca.pem\ncheck-purpose=codesign\nuse-bundle-signing-time=false\n[handlers]\nbootloader-custom-backend=" + root_ + "/backend.sh\n"
            "[slot.rootfs.0]\ndevice=/dev/vdb\ntype=ext4\nbootname=A\nreadonly=true\n[slot.rootfs.1]\ndevice=/dev/vdc\ntype=ext4\nbootname=B\nreadonly=false\n", 0400);
        auto config = read_file("/etc/rauc-lab-dbus.conf", 8192); const std::string old_bus = "/run/rauc-lab/bus"; const auto at = config.find(old_bus); need(at != std::string::npos, "private bus template"); config.replace(at, old_bus.size(), root_ + "/bus.sock"); file("dbus.conf", config, 0400);
        listener_ = high(::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)); int yes = 1; need(!::setsockopt(listener_.get(), SOL_SOCKET, SO_PASSCRED, &yes, sizeof(yes)), "install peer credentials");
        sockaddr_un address{}; address.sun_family = AF_UNIX; const auto path = root_ + "/control.sock"; need(path.size() < sizeof(address.sun_path), "install socket path"); std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
        need(!::bind(listener_.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) && !::chmod(path.c_str(), 0600) && !::listen(listener_.get(), 4), "install socket bind");
    }
    ~Installer() { try { close(); } catch (...) { for (auto* child : {&service_, &bus_}) { if (child->pid > 0) { (void)::kill(-child->pid, SIGKILL); (void)::kill(child->pid, SIGKILL); } } } }
    void start() {
        launch(bus_, "dbus", "dbus"); const auto deadline = std::chrono::steady_clock::now() + 5s; struct stat stamp{};
        while (::lstat((root_ + "/bus.sock").c_str(), &stamp) != 0) { need(std::chrono::steady_clock::now() < deadline, "install bus ready"); std::this_thread::sleep_for(10ms); }
        need(S_ISSOCK(stamp.st_mode), "private bus socket"); launch(service_, "service", "service"); service_pidfd_ = high(static_cast<int>(::syscall(SYS_pidfd_open, service_.pid, 0)));
        for (unsigned i = 0; i < 10; ++i) { if (command("status", "startup-" + std::to_string(i)) == 0) {
                struct stat held{}, inherited{}; const auto path = "/proc/" + std::to_string(service_.pid) + "/fd/8";
                need(!::fstat(lease_, &held) && !::stat(path.c_str(), &inherited) && held.st_dev == inherited.st_dev && held.st_ino == inherited.st_ino, "actual installer lease inheritance"); return;
            } std::this_thread::sleep_for(20ms); }
        throw std::runtime_error("installer startup");
    }
    void close() { stop(service_); stop(bus_); }
    int command(const std::string& role, const std::string& log,int request=-1,int reply=-1) {
        Child child; launch(child, role, log,request,reply); last_child_=child.pid; const auto deadline = std::chrono::steady_clock::now() + 90s;
        auto next_sample = std::chrono::steady_clock::now();
        for (;;) {
            int status{}; const auto result = ::waitpid(child.pid, &status, WNOHANG);
            if (result == child.pid) {
                child.pid = -1;
                if (role.starts_with("reader-")) {
                    const auto until=std::chrono::steady_clock::now()+5s;
                    for (;;) {
                        int pending{}; while (::waitpid(-last_child_,&pending,WNOHANG)>0) {}
                        if (::kill(-last_child_,0)<0 && errno==ESRCH) { break; }
                        need(std::chrono::steady_clock::now()<until,"candidate reader group not quiesced"); std::this_thread::sleep_for(5ms);
                    }
                }
                return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
            }
            need(result == 0 || (result < 0 && errno == EINTR), "install command wait"); need(std::chrono::steady_clock::now() < deadline, "install command deadline");
            if (std::chrono::steady_clock::now() >= next_sample) { sample(); next_sample = std::chrono::steady_clock::now() + 100ms; }
            pollfd readable{listener_.get(), POLLIN, 0}; if (::poll(&readable, 1, 5) > 0 && (readable.revents & POLLIN)) { serve(); }
        }
    }
    std::string log(const std::string& name) const { return read_file((root_ + '/' + name + ".log").c_str(), 1024 * 1024); }
    const std::string& operation() const { return op_; }
    unsigned bad_requests() const { return bad_; }
    std::uint64_t sampled_pss() const { return max_pss_; }
    std::uint64_t sampled_available() const { return min_available_; }
    pid_t last_child() const { return last_child_; }
private:
    void sample() {
        if (service_.pid<=0) { return; }
        for (const auto& [path, field] : std::array<std::pair<std::string, std::string>, 2>{{{"/proc/" + std::to_string(service_.pid) + "/smaps_rollup", "Pss:"}, {"/proc/meminfo", "MemAvailable:"}}}) {
            // Service may still be in the fixed launcher at the first startup sample.
            std::istringstream input(read_file(path.c_str(), 16384)); std::string line;
            while (std::getline(input, line)) { std::istringstream fields(line); std::string key; std::uint64_t value{}; if (fields >> key >> value && key == field) { if (key == "Pss:") { max_pss_ = std::max(max_pss_, value); } else { min_available_ = std::min(min_available_, value); } } }
        }
    }
    void file(const std::string& name, const std::string& bytes, mode_t mode) {
        Fd fd(::open((root_ + '/' + name).c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode)); need(fd.get() >= 0, "install config"); write_all(fd.get(), bytes); need(!::fchmod(fd.get(), mode), "install config mode");
    }
    void launch(Child& child, const std::string& role, const std::string& name,int request=-1,int reply=-1) {
        auto output = high(::open((root_ + '/' + name + ".log").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); auto parent = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0))); SpawnActions actions;
        need(!::posix_spawn_file_actions_adddup2(&actions.actions, output.get(), 1) && !::posix_spawn_file_actions_adddup2(&actions.actions, output.get(), 2) && !::posix_spawn_file_actions_adddup2(&actions.actions, parent.get(), 9), "install role descriptors");
        for (int fd = 3; fd < 9; ++fd) { need(!::posix_spawn_file_actions_addclose(&actions.actions, fd), "install close descriptor"); }
        if (role == "service") { need(!::posix_spawn_file_actions_adddup2(&actions.actions, lease_, 8), "install owner lease"); }
        if (role.starts_with("reader-")) {
            need(request>=10 && reply>=10 && !::posix_spawn_file_actions_adddup2(&actions.actions,request,6) &&
                !::posix_spawn_file_actions_adddup2(&actions.actions,reply,7) && !::posix_spawn_file_actions_adddup2(&actions.actions,lease_,8),"candidate reader descriptors");
        }
        need(!::posix_spawn_file_actions_addclosefrom_np(&actions.actions, 10), "install closefrom");
        const auto number = std::to_string(::getpid()); char exe[] = "rauc-install-lab", fixed[] = "role", path[] = "PATH=/bin", libraries[] = "LD_LIBRARY_PATH=/lib", locale[] = "LC_ALL=C";
        char* argv[]{exe, fixed, const_cast<char*>(role.c_str()), op_.data(), const_cast<char*>(number.c_str()), nullptr}; char* env[]{path, libraries, locale, nullptr};
        pid_t pid{-1}; need(!::posix_spawn(&pid, "/bin/rauc-install-lab", &actions.actions, &actions.attributes, argv, env), "install spawn"); child.pid = pid;
    }
    void serve() {
        auto connection = high(::accept4(listener_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK)); std::string value, reason = "peer"; bool ok{};
        try {
            need(++requests_ <= 128, "install peer quota"); ucred identity{}; socklen_t size = sizeof(identity); need(!::getsockopt(connection.get(), SOL_SOCKET, SO_PEERCRED, &identity, &size) && size == sizeof(identity) && identity.uid == 0 && identity.gid == 0 && ::getsid(identity.pid) == service_.pid, "install peer session");
            int raw{-1}; size = sizeof(raw); need(!::getsockopt(connection.get(), SOL_SOCKET, SO_PEERPIDFD, &raw, &size) && size == sizeof(raw), "install peer pidfd"); auto peer_pidfd = high(raw);
            pollfd readable{connection.get(), POLLIN, 0}; need(::poll(&readable, 1, 1000) > 0 && (readable.revents & POLLIN), "install peer read deadline");
            std::array<char, 513> bytes{}; alignas(cmsghdr) std::array<char, CMSG_SPACE(sizeof(ucred))> controls{}; iovec data{bytes.data(), bytes.size()}; msghdr message{}; message.msg_iov = &data; message.msg_iovlen = 1; message.msg_control = controls.data(); message.msg_controllen = controls.size();
            const auto count = ::recvmsg(connection.get(), &message, MSG_DONTWAIT | MSG_TRUNC); need(count > 0 && static_cast<std::size_t>(count) < bytes.size() && !(message.msg_flags & (MSG_TRUNC | MSG_CTRUNC)), "install peer frame");
            const auto* control = CMSG_FIRSTHDR(&message); need(control && control->cmsg_level == SOL_SOCKET && control->cmsg_type == SCM_CREDENTIALS && control->cmsg_len == CMSG_LEN(sizeof(ucred)), "install message credentials"); ucred sender{}; std::memcpy(&sender, CMSG_DATA(control), sizeof(sender));
            pollfd alive[]{{peer_pidfd.get(), POLLIN, 0}, {service_pidfd_.get(), POLLIN, 0}}; need(sender.pid == identity.pid && sender.uid == identity.uid && sender.gid == identity.gid && ::poll(alive, 2, 0) == 0, "install requester alive");
            reason = "scope"; const auto args = peer::request({bytes.data(), static_cast<std::size_t>(count)}, op_); need(args.has_value(), "install peer grammar");
            const auto operation = window(clock_); const auto captured = sbk::edge::platform::linux::capture_linux_nor_boot(policy_, operation); need(captured.boot != nullptr && captured.boot->facts().current_bootname == "A", "install boot context");
            const auto state = variables(environment()); need(state.at("BOOT_ORDER") == "A B" && state.at("BOOT_B_LEFT") == "0", "inactive B must stay disabled");
            if (*args == std::vector<std::string>{"get-current"} || *args == std::vector<std::string>{"get-primary"}) { value = "A"; }
            else if (args->at(0) == "get-state") { need(args->at(1) == "A" || args->at(1) == "B", "install known slot"); value = args->at(1) == "A" ? "good" : "bad"; }
            else { need(*args == std::vector<std::string>{"set-state", "B", "bad"}, "install cannot activate"); ++bad_; }
            need(captured.boot->check(operation) == sbk::edge::platform::linux::ReleaseFilesError::none && ::poll(alive, 2, 0) == 0, "install context expired"); ok = true; reason.clear();
        } catch (...) {}
        const auto response = Json{{"version", 1}, {"ok", ok}, {"value", ok ? value : ""}, {"reason", reason}}.dump();
        need(::send(connection.get(), response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(response.size()), "install peer reply");
    }
    int lease_; sbk::edge::platform::linux::NorBootPolicy policy_; Clock clock_; std::string op_, root_; Fd listener_, service_pidfd_; Child bus_, service_; pid_t last_child_{-1}; unsigned requests_{}, bad_{}; std::uint64_t max_pss_{}, min_available_{std::numeric_limits<std::uint64_t>::max()};
};

Json candidate_gate(Installer& installer,const Json& settings,const std::string& raw_policy,const std::string& which,const std::string& active,const std::string& boot) {
    namespace source=sbk::edge::root_reader_source;
    Fd payload(::open("/bundle",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)); const auto name=which+".raucb";
    const auto bundle=source::open_file(payload.get(),name.c_str()); const auto stamp=source::stat(bundle.get()); source::protected_file(stamp,0,0,256*1024*1024,false);
    const auto digest=source::hash_file(bundle.get(),static_cast<std::uint64_t>(stamp.st_size));
    need(settings.at("reader_bundles").at(which)==digest,"candidate exact policy bundle");
    Clock clock; const auto now=clock.now(); need(now.has_value(),"candidate original clock");
    const Json q{{"format","sbk.edge.qemu.candidate-reader-request"},{"version",1},{"operation",installer.operation()},{"selector",which},{"boot",boot},
        {"policy_sha256",record::sha(raw_policy)},{"active_sha256",active},{"bundle_sha256",digest},{"bundle_bytes",stamp.st_size},
        {"issued_monotonic_ms",now->monotonic_ms},{"issued_boottime_ms",now->boottime_ms},{"deadline_ms",now->monotonic_ms+candidate_wire::lifetime_ms}};
    auto request=candidate_wire::sealed_request(q); request=high(::fcntl(request.get(),F_DUPFD_CLOEXEC,10));
    auto response=candidate_wire::reply(); response=high(::fcntl(response.get(),F_DUPFD_CLOEXEC,10));
    const auto status=installer.command("reader-"+which,"reader-"+which,request.get(),response.get());
    if (status!=0) {
        std::cerr<<"candidate reader "<<which<<" exit="<<status<<'\n';
        for (const auto& name:{"reader-"+which,"reader-"+which+"-rauc"}) {
            try {
                const auto log=installer.log(name); const auto begin=log.size()>4096 ? log.size()-4096 : 0;
                std::cerr<<name<<": "<<log.substr(begin)<<'\n';
            } catch (const std::exception&) { std::cerr<<name<<": diagnostic unavailable\n"; }
        }
        throw std::runtime_error("candidate reader infrastructure failed");
    }
    const auto proof=candidate_wire::read_reply(response.get()); candidate_wire::result(proof,q,installer.last_child(),candidate::expected_image(settings,which));
    candidate_wire::live(q,clock); need(source::same(stamp,source::stat(bundle.get())) &&
        source::hash_file(bundle.get(),static_cast<std::uint64_t>(stamp.st_size))==digest,"candidate checked bundle changed");
    return Json{{"event","uboot_candidate_reader_gate"},{"request",q},{"proof",proof},{"reader_quiesced",true},{"production_admission",false}};
}

void receipt(int directory, const Json& value) {
    const auto text = value.dump() + '\n'; need(text.size() <= 4096, "install receipt bound"); Fd fd(::openat(directory, "signed-install-receipt.json", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); need(fd.get() >= 0, "install receipt create"); write_all(fd.get(), text); need(!::fsync(fd.get()) && !::fsync(directory), "install receipt durable");
}
}

int main(int argc, char** argv) {
    try {
        need(::geteuid() == 0, "install Root only"); peer::lab_image();
        if (argc != 1) { role_main(argc, argv); return 0; }
        need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "install subreaper");
        const auto raw_policy=read_file("/etc/sbk-install-policy.json",4096); const auto parsed = sbk::edge::rauc_install_lab::policy(raw_policy); need(parsed.has_value(), "install policy");
        const auto slot_bytes = parsed->at("image_bytes").get<std::uint64_t>();
        const auto boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), active = device_hash("/dev/vdb", slot_bytes), initial = device_hash("/dev/vdc", slot_bytes), before = environment();
        const auto expected_image = parsed->at("image_sha256").get<std::string>();
        need(initial != expected_image, "candidate must differ from old B"); const auto state = variables(before); need(state.at("BOOT_ORDER") == "A B" && state.at("BOOT_B_LEFT") == "0", "B disabled before install");
        Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)); need(journal.get() >= 0, "install journal"); auto lease = owner_lease(journal.get()); Installer installer(lease.get(), parsed->at("compatible").get<std::string>());
        std::optional<Json> reader_admission;
        if (parsed->at("version")==3) {
            const auto inventory=sbk::edge::root_reader_inventory::capture(journal.get(),lease.get());
            struct stat existing{}; need(::fstatat(journal.get(),"signed-install-receipt.json",&existing,AT_SYMLINK_NOFOLLOW)<0 && errno==ENOENT,"one-shot install receipt already exists");
            for (const auto* which:{"badca","tampered","missing","binding","unsupported","legacy"}) {
                const auto checked=candidate_gate(installer,*parsed,raw_policy,which,active,boot); const auto& proof=checked.at("proof");
                need(proof.at("decision")=="denied","candidate negative accepted");
                if (std::string_view(which)=="badca" || std::string_view(which)=="tampered") {
                    const auto log=read_file((peer::directory(installer.operation())+"/reader-"+which+"-rauc.log").c_str(),1024*1024);
                    if (std::string_view(which)=="badca") { need(proof.at("stage")=="bundle" && log.find("signature")!=log.npos && log.find("verification")!=log.npos,"candidate wrong CA reason"); }
                    else { need(proof.at("stage")=="bundle" && log.find("verity")!=log.npos,"candidate verity reason"); }
                } else if (std::string_view(which)=="unsupported") { need(proof.at("stage")=="policy" && proof.at("assessment")=="incompatible","candidate unsupported declaration reason"); }
                else { need(proof.at("stage")=="reader","candidate metadata/legacy reason"); }
                need(device_hash("/dev/vdc",slot_bytes)==initial && environment()==before && sbk::edge::root_reader_inventory::capture(journal.get(),lease.get()).sha256==inventory.sha256,"candidate denial changed persistent state");
                auto event=checked; event["inactive_sha256"]=initial; event["nor_sha256"]=hs(hash(before.data(),before.size())); event["inventory_sha256"]=inventory.sha256;
                event["persistent_unchanged"]=true; std::cout<<event.dump()<<'\n'<<std::flush;
            }
            reader_admission=candidate_gate(installer,*parsed,raw_policy,"valid",active,boot);
            need(reader_admission->at("proof").at("decision")=="compatible" && device_hash("/dev/vdc",slot_bytes)==initial && environment()==before &&
                sbk::edge::root_reader_inventory::capture(journal.get(),lease.get()).sha256==inventory.sha256,"candidate admission did not remain readonly");
            std::cout<<reader_admission->dump()<<'\n'<<std::flush;
        }
        installer.start();
        if (parsed->at("version")!=3) {
            need(installer.command("badca", "badca") != 0, "wrong CA accepted"); const auto wrong = installer.log("badca"); need(wrong.find("signature") != wrong.npos && wrong.find("verification") != wrong.npos && device_hash("/dev/vdc", slot_bytes) == initial && environment() == before, "wrong CA failure reason/state");
            need(installer.command("tampered", "tampered") != 0, "tampered payload accepted"); const auto tampered = installer.log("tampered"); need(tampered.find("verity") != tampered.npos && environment() == before, "tampered payload reason/state");
        } else {
            Clock clock; candidate_wire::live(reader_admission->at("request"),clock);
            namespace source=sbk::edge::root_reader_source; Fd payload(::open("/bundle",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
            const auto bundle=source::open_file(payload.get(),"valid.raucb"); const auto stamp=source::stat(bundle.get());
            need(source::hash_file(bundle.get(),static_cast<std::uint64_t>(stamp.st_size))==reader_admission->at("request").at("bundle_sha256").get<std::string>(),"candidate dispatch artifact changed");
            candidate_wire::live(reader_admission->at("request"),clock); const auto now=clock.now(); need(now.has_value(),"candidate dispatch clock");
            std::cout<<Json{{"event","uboot_candidate_reader_dispatch"},{"operation",installer.operation()},{"boot",boot},{"bundle_sha256",reader_admission->at("request").at("bundle_sha256")},
                {"sampled_monotonic_ms",now->monotonic_ms},{"deadline_ms",reader_admission->at("request").at("deadline_ms")},{"reader_quiesced",true},{"production_admission",false}}.dump()<<'\n'<<std::flush;
        }
        need(installer.command("install", "install") == 0 && installer.bad_requests() > 0, "signed RAUC install failed"); installer.close();
        const auto after = device_hash("/dev/vdc", slot_bytes); need(after == expected_image && device_hash("/dev/vdb", slot_bytes) == active && environment() == before, "signed slot readback/fallback/NOR");
        Json result{{"event", "uboot_signed_install"}, {"version", sbk::edge::rauc_install_lab::receipt_version(*parsed)}, {"operation", installer.operation()}, {"boot", boot}, {"candidate_sha256", after}, {"active_sha256", active}, {"image_bytes", slot_bytes},
            {"wrong_ca_denied", true}, {"tamper_denied", true}, {"inactive_written", true}, {"readback_verified", true}, {"readback_mode", "direct"}, {"child_quiesced", true}, {"boot_activation", false}, {"production_admission", false}, {"max_sampled_rauc_pss_kib", installer.sampled_pss()}, {"min_sampled_mem_available_kib", installer.sampled_available()}};
        if (parsed->at("version") != 1) { for (const auto* field : {"layout", "kernel_sha256", "kernel_release"}) { result[field] = parsed->at(field); } }
        need(sbk::edge::rauc_install_lab::receipt(result.dump()).has_value(), "install output receipt schema");
        receipt(journal.get(), result); std::cout << result.dump() << '\n'; return 0;
    } catch (const std::exception& error) { std::cerr << "RAUC signed install LAB: " << error.what() << '\n'; return 1; }
}

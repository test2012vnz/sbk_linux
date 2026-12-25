#include "boot_effect_recovery.hpp"
#include "rauc_effect_peer.hpp"
#include "rauc_install_policy.hpp"
#include "rauc_install_support.hpp"
#include "rauc_install_guard.hpp"
#include "rauc_candidate_reader.hpp"
#include "rauc_config_install.hpp"
#include "rauc_config_reservation.hpp"
#include "rauc_health_capacity.hpp"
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
namespace slot = sbk::edge::rauc_install_support;
namespace candidate = sbk::edge::candidate_reader_lab;
namespace candidate_wire = sbk::edge::candidate_reader_wire;
namespace generation_record = sbk::edge::rauc_install_record;
namespace generation_journal = sbk::edge::rauc_install_journal;
namespace generation_guard = sbk::edge::rauc_install_guard;
namespace branch=sbk::edge::rauc_config_branch_writer;
namespace journal_slots=sbk::edge::rauc_journal_slots;

std::shared_ptr<journal_slots::Retained> read_history(const Json& scope,int directory,int lease) {
    const bool with_metadata = scope.contains("records");
    const auto& records = with_metadata ? scope.at("records") : scope;
    const auto settings=branch::record_settings(records);
    need(with_metadata == settings.checkpoint_root.has_value(), "candidate checkpoint history scope");
    const auto until=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    if (settings.checkpoint_root) {
        record::exact(scope, {"records", "metadata"});
        auto job = branch::open_job_storage(scope);
        Clock clock;
        const auto operation = window(clock);
        const auto checkpoint = branch::open_job_checkpoint(settings.checkpoint_root, *job.publisher, operation, {until, {}});
        return journal_slots::Retained::open(*job.records,job.record_id,directory,lease,{until,{}},0,0,checkpoint,job.retained_health_windows);
    }
    sbk::edge::update::RootJobRecordStore store(branch::open_files(settings.root));
    return journal_slots::Retained::open(store,settings.reservation_id,directory,lease,{until,{}},0,0,{},settings.retained_health_windows);
}

constexpr int history_seals=F_SEAL_SEAL|F_SEAL_SHRINK|F_SEAL_GROW|F_SEAL_WRITE;
Json history_request(int descriptor){
    const auto stamp=sbk::edge::root_reader_source::stat(descriptor);
    need(S_ISREG(stamp.st_mode)&&stamp.st_uid==0&&stamp.st_size>0&&stamp.st_size<=4096&&
         ::fcntl(descriptor,F_GET_SEALS)==history_seals,"candidate history scope descriptor");
    std::string bytes(static_cast<std::size_t>(stamp.st_size),'\0');
    need(sbk::edge::root_reader_source::read_at(descriptor,0,{reinterpret_cast<unsigned char*>(bytes.data()),bytes.size()}),
         "candidate history scope read");
    return Json::parse(bytes);
}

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
    const bool fixed_reader=role=="reader-fixed-valid";
    const bool reader=fixed_reader||(role.starts_with("reader-") && candidate_wire::selector(role.substr(7)));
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
    if (reader) { const auto which=fixed_reader?std::string("valid"):role.substr(7);
        std::function<std::shared_ptr<sbk::edge::rauc_record_publication::Publisher>(int,int)> history;
        bool health_window{},abandonment{};
        if(fixed_reader){
            const Fd descriptor(5);
            auto records=history_request(descriptor.get());
            const auto& settings = records.contains("records") ? records.at("records") : records;
            const auto resources=branch::record_settings(settings);
            health_window=resources.health_window_root.has_value();
            abandonment=resources.abandonment_root.has_value();
            history=[records=std::move(records)](int directory,int lease){return read_history(records,directory,lease);};
        }
        candidate::inspect(op,which,[&] { return mount_command(op,which); },std::move(history),health_window,abandonment); return; }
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
    Installer(int lease, const std::string& compatible, sbk::edge::platform::linux::NorBootPolicy policy,
              slot::SlotRoles slots, bool generation)
        : lease_(lease), policy_(std::move(policy)), slots_(slots), write_(generation ? Write::waiting : Write::legacy) {
        std::array<unsigned char, 16> nonce{}; need(RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) == 1, "install nonce"); op_ = hs(nonce); root_ = peer::directory(op_);
        need((!::mkdir("/run/rauc-gate", 0700) || errno == EEXIST) && !::mkdir(root_.c_str(), 0700) &&
             !::mkdir((root_ + "/data").c_str(), 0700) && !::mkdir((root_ + "/mount").c_str(), 0700), "install directory");
        file("backend.sh", "#!/bin/sh\nexec /bin/rauc-boot-client-lab " + op_ + " \"$@\"\n", 0500);
        file("system.conf", "[system]\ncompatible=" + compatible + "\nbootloader=custom\nbundle-formats=verity\nmountprefix=" + root_ + "/mount\ndata-directory=" + root_ + "/data\nstatusfile=" + root_ + "/data/status.raucs\nactivate-installed=false\n"
            "[keyring]\npath=/etc/rauc/lab-ca.pem\ncheck-purpose=codesign\nuse-bundle-signing-time=false\n[handlers]\nbootloader-custom-backend=" + root_ + "/backend.sh\n"
            + slot::rauc_slots(slots_), 0400);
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
    void allow_generation_install(generation_journal::Begin published,
            std::chrono::steady_clock::time_point deadline=std::chrono::steady_clock::time_point::max()) {
        need(write_ == Write::waiting && published == generation_journal::Begin::published, "one durable generation install");
        write_until_=deadline;
        write_ = Write::ready;
    }
    int command(const std::string& role, const std::string& log,int request=-1,int reply=-1,int history=-1) {
        if (write_ != Write::legacy) {
            need(role != "badca" && role != "tampered", "generation requires the signed candidate selector");
            if (role == "install") {
                need(write_ == Write::ready, "install dispatch requires a fresh generation intent");
                write_ = Write::dispatched;
            }
        }
        Child child; launch(child, role, log,request,reply,history); last_child_=child.pid; const auto deadline = std::chrono::steady_clock::now() + 90s;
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
    enum class Write { legacy, waiting, ready, dispatched };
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
    void launch(Child& child, const std::string& role, const std::string& name,int request=-1,int reply=-1,int history=-1) {
        auto output = high(::open((root_ + '/' + name + ".log").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600)); auto parent = high(static_cast<int>(::syscall(SYS_pidfd_open, ::getpid(), 0))); SpawnActions actions;
        need(!::posix_spawn_file_actions_adddup2(&actions.actions, output.get(), 1) && !::posix_spawn_file_actions_adddup2(&actions.actions, output.get(), 2) && !::posix_spawn_file_actions_adddup2(&actions.actions, parent.get(), 9), "install role descriptors");
        for (int fd = 3; fd < 9; ++fd) { need(!::posix_spawn_file_actions_addclose(&actions.actions, fd), "install close descriptor"); }
        if (role == "service") { need(!::posix_spawn_file_actions_adddup2(&actions.actions, lease_, 8), "install owner lease"); }
        if (role.starts_with("reader-")) {
            need(request>=10 && reply>=10 && !::posix_spawn_file_actions_adddup2(&actions.actions,request,6) &&
                !::posix_spawn_file_actions_adddup2(&actions.actions,reply,7) && !::posix_spawn_file_actions_adddup2(&actions.actions,lease_,8),"candidate reader descriptors");
        }
        if(history>=0){
            need(role=="reader-fixed-valid"&&history>=10&&!::posix_spawn_file_actions_adddup2(&actions.actions,history,5),
                 "fixed-health candidate history descriptor");
        }
        need(!::posix_spawn_file_actions_addclosefrom_np(&actions.actions, 10), "install closefrom");
        const auto number = std::to_string(::getpid()); char exe[] = "rauc-install-lab", fixed[] = "role", path[] = "PATH=/bin", libraries[] = "LD_LIBRARY_PATH=/lib", locale[] = "LC_ALL=C";
        char* argv[]{exe, fixed, const_cast<char*>(role.c_str()), op_.data(), const_cast<char*>(number.c_str()), nullptr}; char* env[]{path, libraries, locale, nullptr};
        need(role!="install"||std::chrono::steady_clock::now()<write_until_,"install native dispatch deadline");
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
            const auto operation = window(clock_); const auto captured = sbk::edge::platform::linux::capture_linux_nor_boot(policy_, operation);
            need(captured.boot && slot::matches_root(captured.boot->facts(),policy_,slots_,slot::identity(slots_.source()),slot::identity(slots_.target())), "install boot context");
            need(slot::target_disabled(variables(environment()),slots_), "inactive slot must stay disabled");
            if (*args == std::vector<std::string>{"get-current"} || *args == std::vector<std::string>{"get-primary"}) { value = slots_.source().name; }
            else if (args->at(0) == "get-state") {
                need(args->at(1) == slots_.source().name || args->at(1) == slots_.target().name, "install known slot");
                value = args->at(1) == slots_.source().name ? "good" : "bad";
            }
            else { need((write_ == Write::legacy || write_ == Write::dispatched) &&
                        *args == std::vector<std::string>{"set-state", slots_.target().name, "bad"}, "install cannot activate"); ++bad_; }
            need(captured.boot->check(operation) == sbk::edge::platform::linux::ReleaseFilesError::none && ::poll(alive, 2, 0) == 0, "install context expired"); ok = true; reason.clear();
        } catch (...) {}
        const auto response = Json{{"version", 1}, {"ok", ok}, {"value", ok ? value : ""}, {"reason", reason}}.dump();
        need(::send(connection.get(), response.data(), response.size(), MSG_NOSIGNAL | MSG_DONTWAIT) == static_cast<ssize_t>(response.size()), "install peer reply");
    }
    int lease_; sbk::edge::platform::linux::NorBootPolicy policy_; slot::SlotRoles slots_; Write write_;
    std::chrono::steady_clock::time_point write_until_{std::chrono::steady_clock::time_point::max()};
    Clock clock_; std::string op_, root_; Fd listener_, service_pidfd_; Child bus_, service_; pid_t last_child_{-1}; unsigned requests_{}, bad_{}; std::uint64_t max_pss_{}, min_available_{std::numeric_limits<std::uint64_t>::max()};
};

Json candidate_gate(Installer& installer,const Json& settings,const std::string& raw_policy,const std::string& which,
                    const std::string& active,const std::string& boot,const std::optional<Json>& transaction={},const Json* records=nullptr) {
    namespace source=sbk::edge::root_reader_source;
    Fd payload(::open("/bundle",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC)); const auto name=which+".raucb";
    const auto bundle=source::open_file(payload.get(),name.c_str()); const auto stamp=source::stat(bundle.get()); source::protected_file(stamp,0,0,256*1024*1024,false);
    const auto digest=source::hash_file(bundle.get(),static_cast<std::uint64_t>(stamp.st_size));
    need(sbk::edge::rauc_install_lab::expected_bundle(settings,which)==digest,"candidate exact policy bundle");
    Clock clock; const auto now=clock.now(); need(now.has_value(),"candidate original clock");
    Json q{{"format","sbk.edge.qemu.candidate-reader-request"},{"version",transaction ? 2 : 1},{"operation",installer.operation()},{"selector",which},{"boot",boot},
        {"policy_sha256",record::sha(raw_policy)},{"active_sha256",active},{"bundle_sha256",digest},{"bundle_bytes",stamp.st_size},
        {"issued_monotonic_ms",now->monotonic_ms},{"issued_boottime_ms",now->boottime_ms},{"deadline_ms",now->monotonic_ms+candidate_wire::lifetime_ms}};
    if (transaction) { q["transaction"]=*transaction; }
    auto request=candidate_wire::sealed_request(q); request=high(::fcntl(request.get(),F_DUPFD_CLOEXEC,10));
    auto response=candidate_wire::reply(); response=high(::fcntl(response.get(),F_DUPFD_CLOEXEC,10));
    Fd history;
    if(records){
        need(transaction&&which=="valid","fixed-health candidate launch scope");
        history=high(::memfd_create("sbk-candidate-history",MFD_CLOEXEC|MFD_ALLOW_SEALING));
        const auto value=records->dump();
        need(value.size()<=4096,"candidate history request bound");
        write_all(history.get(),value);
        need(!::fcntl(history.get(),F_ADD_SEALS,history_seals),"candidate history scope seals");
    }
    const auto status=installer.command(records?"reader-fixed-valid":"reader-"+which,"reader-"+which,request.get(),response.get(),history.get());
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

std::unique_ptr<sbk::edge::rauc_health_capacity::Bank> reserve_named_health(const generation_journal::Journal& owner,
                                                                         const generation_record::Intent& intent) {
    using Bank=sbk::edge::rauc_health_capacity::Bank;
    const Fd state(::open("/state",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));need(state.get()>=0,"health resource state root");
    const auto name=Bank::directory_name(intent.generation);
    const bool fresh=::mkdirat(state.get(),name.c_str(),0700)==0;need(fresh||errno==EEXIST,"health resource directory create");
    const Fd directory(::openat(state.get(),name.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    need(directory.get()>=0,"health resource directory open");
    if(fresh){need(!::fchmod(directory.get(),0700),"health resource directory mode");}
    const auto lease=owner_lease(directory.get());need(!::fsync(state.get()),"health resource parent sync");
    return Bank::preallocate_named(owner,state.get(),directory.get(),lease.get(),intent,Bank::max_sessions);
}
}

int main(int argc, char** argv) {
    try {
        need(::geteuid() == 0, "install Root only"); peer::lab_image();
        const bool preflight=argc==2 && std::string_view(argv[1])=="--candidate-only";
        const bool generation_write=argc==2 && std::string_view(argv[1])=="--install-generation";
        const bool config_install=argc==3 && std::string_view(argv[1])=="--install-config-generation";
        const bool config_reserve=argc==3 && std::string_view(argv[1])=="--reserve-config-generation";
        const bool cow_mode=config_install||config_reserve;
        const bool generation=preflight || generation_write || cow_mode;
        need(!cow_mode||(!::getuid()&&!::getgid()&&!::getegid()),"COW installer Root identity");
        if (argc != 1 && !generation) { role_main(argc, argv); return 0; }
        need(!::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0), "install subreaper");
        const auto mount_namespace = cow_mode ? sbk::edge::rauc_config_slot_mount::enter_for_policy(argv[2]) : nullptr;
        const auto raw_policy=read_file("/etc/sbk-install-policy.json",4096); const auto parsed = sbk::edge::rauc_install_lab::policy(raw_policy); need(parsed.has_value(), "install policy");
        need(generation== (parsed->at("version")==4),"generation policy requires an explicit mode");
        const auto slot_bytes = parsed->at("image_bytes").get<std::uint64_t>();
        Fd journal(::open("/state/nor-guard", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
        need(journal.get() >= 0, "install journal");
        const auto lease = owner_lease(journal.get(),cow_mode);
        auto boot_policy=sbk::edge::boot_lab::load_policy("/etc/sbk-boot-source.json");
        Clock boot_clock;
        const auto boot_window=window(boot_clock);
        const auto captured=sbk::edge::platform::linux::capture_linux_nor_boot(boot_policy,boot_window);
        need(captured.boot!=nullptr,"install native boot context");
        const auto slots=slot::roles(captured.boot->facts().current_bootname);
        need(slots && (generation || slots->running==slot::Slot::a),"install source slot mode");
        need(slot::matches_root(captured.boot->facts(),boot_policy,*slots,slot::identity(slots->source()),slot::identity(slots->target())),
             "install source and target device scope");
        const auto boot = read_file("/proc/sys/kernel/random/boot_id", 64).substr(0, 36), before = environment();
        need((generation || slot::target_disabled(variables(before),*slots)) && captured.boot->check(boot_window)==sbk::edge::platform::linux::ReleaseFilesError::none,
             "install boot sample and inactive slot scope");
        const auto active=device_hash(slots->source().device,slot_bytes), initial=device_hash(slots->target().device,slot_bytes);
        const auto expected_image = parsed->at("image_sha256").get<std::string>();
        need(initial != expected_image, "candidate must differ from old target");
        Installer installer(lease.get(), parsed->at("compatible").get<std::string>(),boot_policy,*slots,generation);
        if (generation) {
            namespace inventory=sbk::edge::root_reader_inventory;
            const auto nor=sbk::edge::rauc_install_nor::stamp(before,*slots);
            need(nor.source_attempts>0,"generation candidate source has no boot attempts");
            std::optional<Json> records;
            std::optional<std::filesystem::path> health_window_root;
            if(cow_mode){
                const auto operation=window(boot_clock);
                const auto policy=branch::pin_policy(branch::development::root_branch_path(Json(argv[2])),operation);
                const auto config=config_reserve?branch::read_policy(policy->bytes(),"sbk.edge.rauc-config-reserve",
                    {"format","version","plan_path","installed_trust","candidate","metadata","records"},"manager_startup"):
                    branch::read_policy(policy->bytes(),"sbk.edge.rauc-config-install",
                    {"format","version","scope","installed_trust","candidate","metadata","records","manager"});
                const auto& scope = config.at("records");
                health_window_root = branch::record_settings(scope).health_window_root;
                if(config_reserve){
                    sbk::edge::rauc_config_reservation::check_b8_manager_capacity(config,*parsed,operation);
                }
                records = scope.contains("lineage_checkpoint") ? Json{{"records",scope},{"metadata",config.at("metadata")}} : scope;
            }
            const auto read_inventory=[&] {
                const auto history=records?read_history(*records,journal.get(),lease.get()):nullptr;
                return inventory::capture(journal.get(),lease.get(),{},0,0,inventory::FormatSet::fallback_install,history.get());
            };
            const auto snapshot=read_inventory();
            need(snapshot.entries<=generation_journal::max_native_install_entries,"generation journal has no space for install and health");
            need(snapshot.latest_generation<std::numeric_limits<std::uint32_t>::max(),"candidate next generation exhausted");
            const Json transaction{{"generation",snapshot.latest_generation+1U},{"job",parsed->at("job")},
                {"release_sha256",parsed->at("release_sha256")},{"source_slot",slots->source().name},{"target_slot",slots->target().name},
                {"target_before_sha256",initial},{"inventory_sha256",snapshot.sha256}};
            auto checked=candidate_gate(installer,*parsed,raw_policy,"valid",active,boot,transaction,records?&*records:nullptr);
            need(environment()==before && read_inventory().sha256==snapshot.sha256 &&
                 device_hash(slots->source().device,slot_bytes)==active && device_hash(slots->target().device,slot_bytes)==initial,
                 "generation candidate preflight changed durable state");
            checked["event"]="uboot_generation_candidate_gate";
            checked["persistent_unchanged"]=true;
            checked["nor_sha256"]=nor.sector_sha256;
            std::cout<<checked.dump()<<'\n'<<std::flush;
            const bool compatible=checked.at("proof").at("decision")=="compatible";
            if (preflight || !compatible) { return compatible ? 0 : 1; }

            const generation_journal::Journal named(journal.get(),lease.get(),generation_journal::DisarmPolicy::required,0,0,{},
                generation_journal::FallbackPolicy::supported);
            const auto confirmed=[&] {
                if (snapshot.latest_generation==0) {
                    return generation_guard::bootstrap_confirmation(journal.get(),1,*slots,active,before);
                }
                const auto history=records?read_history(*records,journal.get(),lease.get()):nullptr;
                const generation_journal::Journal before_install(journal.get(),lease.get(),generation_journal::DisarmPolicy::required,
                    0,0,{},generation_journal::FallbackPolicy::supported,history);
                const auto previous=before_install.latest_good();
                need(previous && previous->value.generation==snapshot.latest_generation && previous->value.source_sha256==active &&
                     previous->value.other_sha256==initial && sbk::edge::rauc_last_good_record::matches_boot(previous->value,boot,slots->running,nor),
                     "generation install needs current last-good proof");
                return record::sha(previous->bytes);
            }();
            const auto& request=checked.at("request");
            const auto check_devices=[&] {
                const auto native_window=window(boot_clock);
                const auto native=sbk::edge::platform::linux::capture_linux_nor_boot(boot_policy,native_window);
                need(native.boot && generation_guard::boot_matches(native.boot->facts(),*slots,boot) &&
                     slot::matches_root(native.boot->facts(),boot_policy,*slots,slot::identity(slots->source()),slot::identity(slots->target())),
                     "generation dispatch device scope");
            };
            generation_record::Intent intent{snapshot.latest_generation+1U,parsed->at("job").get<std::string>(),
                parsed->at("release_sha256").get<std::string>(),boot,slots->running,generation_record::read_slot(transaction.at("target_slot")),
                slot_bytes,request.at("bundle_sha256").get<std::string>(),record::sha(raw_policy),snapshot.sha256,active,initial,expected_image,nor};
            if(config_reserve){
                Json ready;
                try{ready=sbk::edge::rauc_config_reservation::run(argv[2],boot_policy,intent,journal.get(),lease.get(),boot_clock,mount_namespace.get());}
                catch(const Json::exception&){throw std::runtime_error("COW reservation policy JSON");}
                check_devices();
                need(environment()==before&&read_inventory().sha256==snapshot.sha256,"COW reservation changed NOR or install journal");
                std::cout<<ready.dump()<<'\n'<<std::flush;
                return 0;
            }
            auto cow=[&]()->std::unique_ptr<sbk::edge::rauc_config_install::Job> {
                if(!config_install){return {};}
                try{return std::make_unique<sbk::edge::rauc_config_install::Job>(argv[2],boot_policy,intent,boot_clock,
                    mount_namespace.get(),snapshot.checkpoint_sha256,health_window_root);}
                catch(const Json::exception&){throw std::runtime_error("COW install policy JSON");}
            }();
            auto health_bank=cow?nullptr:reserve_named_health(named,intent);
            std::unique_ptr<generation_journal::Journal> mapped;
            const auto open_owner=[&](const auto& final_intent)->const generation_journal::Journal& {
                if(!cow){return named;}
                auto publication=cow->bind(journal.get(),lease.get(),final_intent);
                mapped=std::make_unique<generation_journal::Journal>(journal.get(),lease.get(),generation_journal::DisarmPolicy::required,
                    0,0,generation_journal::Journal::Cut{},generation_journal::FallbackPolicy::supported,std::move(publication));
                return *mapped;
            };
            const auto check=[&] {
                candidate_wire::live(request,boot_clock);
                check_devices();
                if(cow){cow->check_effect();}
                else{health_bank->check_pending();}
                candidate_wire::live(request,boot_clock);
            };
            if(cow){cow->begin_effect();cow->prepare_reference();}
            check();
            if(health_bank){std::cout<<Json{{"event","uboot_generation_health_capacity_ready"},{"boot",boot},{"generation",intent.generation},{"job",intent.job},
                {"preallocation_sha256",health_bank->preallocation_sha256()},{"sessions",health_bank->sessions()},{"production_admission",false}}.dump()<<'\n'<<std::flush;}
            const auto deadline=[&] { return cow?cow->deadline_ms():std::numeric_limits<std::int64_t>::max(); };
            const auto disarmed=generation_guard::apply_with_journal(lease.get(),boot_policy,*slots,intent,confirmed,before,open_owner,check,deadline);
            const auto& owner=cow?*mapped:named;
            std::cout<<Json{{"event","uboot_generation_target_disabled"},{"receipt",Json::parse(sbk::edge::rauc_disarm_record::encode(disarmed))},
                {"nor_write_required",nor.target_attempts!=0},{"production_admission",false}}.dump()<<'\n'<<std::flush;

            const bool managed_target = cow && cow->manages_target_mount();
            if (!managed_target) { installer.start(); }
            namespace source=sbk::edge::root_reader_source;
            const Fd payload(::open("/bundle",O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
            const auto bundle=source::open_file(payload.get(),"valid.raucb");
            const auto bundle_stamp=source::stat(bundle.get());
            struct statvfs bundle_volume{};
            need(!::fstatvfs(bundle.get(),&bundle_volume) && (bundle_volume.f_flag&ST_RDONLY) && request.at("bundle_bytes")==bundle_stamp.st_size &&
                 intent.bundle_sha256==source::hash_file(bundle.get(),static_cast<std::uint64_t>(bundle_stamp.st_size)) &&
                 source::same(bundle_stamp,source::stat(bundle.get())),"generation dispatch artifact changed");
            const auto observe=[&] {
                const auto source_sha=device_hash(slots->source().device,slot_bytes), target_sha=device_hash(slots->target().device,slot_bytes);
                return generation_record::Observation{boot,slots->running,slot_bytes,source_sha,target_sha,
                    sbk::edge::rauc_install_nor::stamp(environment(),*slots)};
            };
            if (managed_target) {
                cow->begin_effect();
                cow->release_target_for_install();
                installer.start();
            }
            const auto preimage=observe();
            if(cow && !managed_target){cow->begin_effect();}
            check();
            const auto admitted=owner.prepare(intent,preimage);
            check();
            const auto dispatch_bundle=source::open_file(payload.get(),"valid.raucb");
            need(source::same(bundle_stamp,source::stat(dispatch_bundle.get())) &&
                 intent.nor_before.sector_sha256==record::sha(environment()),"generation dispatch artifact/NOR changed");
            check();
            const auto dispatch_deadline=cow?std::chrono::steady_clock::time_point{std::chrono::milliseconds{cow->deadline_ms()}}:
                std::chrono::steady_clock::time_point::max();
            installer.allow_generation_install(admitted,dispatch_deadline);
            const auto status=installer.command("install","install");
            installer.close();
            const bool clean=status==0 && installer.bad_requests()>0;
            const auto readback=observe();
            check_devices();
            const auto installed=owner.complete(intent.generation,readback,true,!clean);
            need(clean && installed.outcome==generation_record::Readback::installed,"generation install result; inspect durable journal");
            if(cow){cow->publish_reference(intent,installed);}
            if(health_bank){health_bank->seal_installed();}
            std::cout<<Json{{"event","uboot_generation_installed"},{"receipt",Json::parse(generation_record::encode_receipt(installed))},
                {"boot_activation",false},{"production_admission",false},
                {"health_capacity_sessions",health_bank?health_bank->sessions():sbk::edge::rauc_fixed_health_slots::maximum_boots},
                {"max_sampled_rauc_pss_kib",installer.sampled_pss()},
                {"min_sampled_mem_available_kib",installer.sampled_available()}}.dump()<<'\n'<<std::flush;
            return 0;
        }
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
                need(device_hash(slots->target().device,slot_bytes)==initial && environment()==before && sbk::edge::root_reader_inventory::capture(journal.get(),lease.get()).sha256==inventory.sha256,"candidate denial changed persistent state");
                auto event=checked; event["inactive_sha256"]=initial; event["nor_sha256"]=hs(hash(before.data(),before.size())); event["inventory_sha256"]=inventory.sha256;
                event["persistent_unchanged"]=true; std::cout<<event.dump()<<'\n'<<std::flush;
            }
            reader_admission=candidate_gate(installer,*parsed,raw_policy,"valid",active,boot);
            need(reader_admission->at("proof").at("decision")=="compatible" && device_hash(slots->target().device,slot_bytes)==initial && environment()==before &&
                sbk::edge::root_reader_inventory::capture(journal.get(),lease.get()).sha256==inventory.sha256,"candidate admission did not remain readonly");
            std::cout<<reader_admission->dump()<<'\n'<<std::flush;
        }
        installer.start();
        if (parsed->at("version")!=3) {
            need(installer.command("badca", "badca") != 0, "wrong CA accepted"); const auto wrong = installer.log("badca"); need(wrong.find("signature") != wrong.npos && wrong.find("verification") != wrong.npos && device_hash(slots->target().device, slot_bytes) == initial && environment() == before, "wrong CA failure reason/state");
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
        const auto after = device_hash(slots->target().device, slot_bytes); need(after == expected_image && device_hash(slots->source().device, slot_bytes) == active && environment() == before, "signed slot readback/fallback/NOR");
        Json result{{"event", "uboot_signed_install"}, {"version", sbk::edge::rauc_install_lab::receipt_version(*parsed)}, {"operation", installer.operation()}, {"boot", boot}, {"candidate_sha256", after}, {"active_sha256", active}, {"image_bytes", slot_bytes},
            {"wrong_ca_denied", true}, {"tamper_denied", true}, {"inactive_written", true}, {"readback_verified", true}, {"readback_mode", "direct"}, {"child_quiesced", true}, {"boot_activation", false}, {"production_admission", false}, {"max_sampled_rauc_pss_kib", installer.sampled_pss()}, {"min_sampled_mem_available_kib", installer.sampled_available()}};
        if (parsed->at("version") != 1) { for (const auto* field : {"layout", "kernel_sha256", "kernel_release"}) { result[field] = parsed->at(field); } }
        need(sbk::edge::rauc_install_lab::receipt(result.dump()).has_value(), "install output receipt schema");
        receipt(journal.get(), result); std::cout << result.dump() << '\n'; return 0;
    } catch (const std::exception& error) { std::cerr << "RAUC signed install LAB: " << error.what() << '\n'; return 1; }
}

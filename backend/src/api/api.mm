#include "dm.hpp"
#include "fisch.hpp"
#include "remote.hpp"
#import <Cocoa/Cocoa.h>
#include <cstring>
#include <algorithm>
#include <thread>
#include <array>
#include <chrono>
#include <libproc.h>
#include <limits>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

namespace api {

static std::atomic_flag closing = ATOMIC_FLAG_INIT;

static void quit(int) {
    closing.test_and_set(std::memory_order_relaxed);
}

bool stopping() {
    return closing.test(std::memory_order_relaxed);
}

// httplib marks its Server as decommissioned after one failed bind, so check
// that a port is free before handing it to Server::start (same socket options).
static bool portFree(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;

    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    bool free = bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    close(fd);
    return free;
}

std::vector<Process> robloxProcesses() {
    std::vector<Process> out;

    auto size = proc_listpids(PROC_ALL_PIDS, 0, nullptr, 0);

    if (size <= 0)
        return out;

    std::vector<pid_t> pids(static_cast<size_t>(size) / sizeof(pid_t) + 64);
    auto bytes = proc_listpids(PROC_ALL_PIDS, 0, pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));

    if (bytes <= 0)
        return out;

    for (size_t i = 0; i < static_cast<size_t>(bytes) / sizeof(pid_t); i++) {
        char name[256]{};

        if (proc_name(pids[i], name, sizeof(name)) <= 0 || std::strcmp(name, "RobloxPlayer") != 0)
            continue;

        proc_bsdinfo info{};

        if (proc_pidinfo(pids[i], PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info))
            continue;

        Process proc{pids[i], info.pbi_start_tvsec, info.pbi_start_tvusec};
        task_t task = MACH_PORT_NULL;

        if (memory::inspect(proc.pid, task, proc.image, proc.arch)) {
            auto ptr = proc.arch == CPU_TYPE_X86_64 ? X86Offsets::FakeDataModel::Pointer : ArmOffsets::FakeDataModel::Pointer;
            auto offset = proc.arch == CPU_TYPE_X86_64 ? X86Offsets::FakeDataModel::RealDataModel : ArmOffsets::FakeDataModel::RealDataModel;

            uintptr_t fake = 0;
            uintptr_t game = 0;

            proc.ready = memory::read(task, proc.image + ptr, &fake, sizeof(fake)) && memory::valid(fake) &&
                memory::read(task, fake + offset, &game, sizeof(game)) && memory::valid(game);

            mach_port_deallocate(mach_task_self(), task);
        }

        out.push_back(proc);
    }

    return out;
}

Attachment::~Attachment() {
    if (target.task != MACH_PORT_NULL)
        mach_port_deallocate(mach_task_self(), target.task);
}

Client::Client(const config::Data& defaults) : settings(std::make_shared<config::State>(defaults)), server(settings) {
    remote = std::make_shared<remote::monitor::Capture>();
    server.route = [this](const std::string& method, const std::string& path, const std::string& body) -> std::pair<int, std::string> {
        auto attached = std::atomic_load(&handle);

        if (path == "aimdebug") {
            if (method != "GET")
                return {405, {}};
            return {200, input::traceJson()};
        }

        if (path == "position/save" || path == "position/teleport") {
            if (!attached)
                return {503, {}};

            bind(this);
            if (method != "POST")
                return {405, {}};

            bool ok = path == "position/save" ? position::save() : position::teleport();
            return ok ? std::pair{200, std::string("{\"ok\":true}")} : std::pair{409, std::string("{\"error\":\"position unavailable\"}")};
        }

        if (path == "players" || path.rfind("players/", 0) == 0) {
            if (!attached)
                return {503, {}};

            bind(this);
            return playerRequest(method, path, body);
        }

        if (path == "instances" || path.rfind("instances/", 0) == 0) {
            if (!attached)
                return {503, {}};

            bind(this);
            return instanceRequest(method, path);
        }

        if (path == "game") {
            if (!attached)
                return {503, {}};

            bind(this);
            return gameRequest(method, path);
        }

        if (path == "place") {
            // Answers even without a Roblox process, with placeId 0.
            bind(this);
            return placeRequest(method, path);
        }

        if (path == "remote") {
            if (!attached)
                return {503, {}};

            bind(this);
            return remoteRequest(method, path);
        }

        if (path.rfind("fisch/", 0) == 0) {
            if (!attached)
                return {503, {}};

            bind(this);
            return fisch::request(method, path, body);
        }

        if (path == "pfmods/state") {
            if (method != "GET")
                return {405, {}};
            if (!attached)
                return {503, {}};

            bind(this);
            return {200, pfmods::state()};
        }

        if (path == "pftracers/state") {
            if (method != "GET")
                return {405, {}};
            if (!attached)
                return {503, {}};

            bind(this);
            return {200, games::phantomforces::tracers::state()};
        }

        return {405, {}};
    };
}

bool Client::attach(const Process& value) {
    auto target = std::make_shared<Attachment>();

    if (!memory::inspect(value.pid, target->target.task, target->target.base, target->target.arch))
        return false;

    target->target.pid = value.pid;

    proc_bsdinfo info{};

    if (proc_pidinfo(value.pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info)) != sizeof(info) || info.pbi_start_tvsec != value.sec || info.pbi_start_tvusec != value.usec)
        return false;

    clear();
    proc = value;
    std::atomic_store(&handle, std::move(target));

    return true;
}

void Client::detach() {
    {
        std::lock_guard<std::mutex> hold(lock);
        std::atomic_store(&handle, std::shared_ptr<Attachment>{});
        proc = {};
    }

    clear();
}

void Client::clear() {
    remote->stop();
    flying = false;
    moved = false;
    rescuing = false;
    silentTarget = 0;
    click = false;
    {
        std::lock_guard hold(positionLock);
        savedPosition = {};
        hasSavedPosition = false;
    }
    input = false;
    inputId = UINT64_MAX;
    game = 0;
    ++epoch;

    std::scoped_lock hold(player.lock, npcs.lock, wall, playersLock, pfTracerLock);

    walls.reset();
    frames = {};
    pfTracers.clear();
    fischFrames.clear();
    poses.clear();
    headshots.clear();

    for (auto& key : keys)
        key = false;

    player.data = {};
    player.next = {};

    npcs.saved.clear();
}

static thread_local Client* bound = nullptr;
static thread_local std::shared_ptr<Attachment> active;
static thread_local memory::Target empty;
static thread_local config::Data options{};

void bind(Client* client) {
    bound = client;
    refresh();
}

bool refresh() {
    if (!bound) {
        memory::use(nullptr);
        active.reset();
        return false;
    }

    options = bound->settings->current();

    auto target = std::atomic_load(&bound->handle);
    memory::use(target ? &target->target : &empty);
    active = std::move(target);

    auto game = bound->game.load();

    return active && game && gov::game(memory::base()) == game;
}

bool ready() {
    return !bound || refresh();
}

Client* current() {
    return bound;
}

Store& store() {
    return bound->saved;
}

Core::Core(const config::Data& value) : defaults(value) {}

bool Core::update(std::vector<Process> list) {
    std::sort(list.begin(), list.end(), [](const Process& left, const Process& right) {
        if (left.sec != right.sec)
            return left.sec < right.sec;

        if (left.usec != right.usec)
            return left.usec < right.usec;

        return left.pid < right.pid;
    });

    list.erase(std::unique(list.begin(), list.end()), list.end());

    for (auto& client : clients) {
        if (client->proc.pid && std::find(list.begin(), list.end(), client->proc) == list.end())
            client->detach();
    }

    for (const auto& proc : list) {
        auto found = std::find_if(clients.begin(), clients.end(), [&](const auto& client) {
            return client->proc == proc;
        });

        if (found != clients.end()) {
            (*found)->proc = proc;
            continue;
        }

        if (!proc.ready)
            continue;

        auto free = std::find_if(clients.begin(), clients.end(), [](const auto& client) {
            return client->proc.pid == 0;
        });

        if (free != clients.end()) {
            if (!(*free)->attach(proc))
                return false;

            continue;
        }

        if (clients.size() > std::numeric_limits<uint16_t>::max() - 6760)
            return false;

        auto client = std::make_unique<Client>(defaults);

        if (!client->attach(proc))
            return false;

        // The frontend scans 6760-6775. Skip a port held by an older backend
        // process so the new client can still connect.
        bool listening = false;
        for (uint16_t offset = 0; offset < 16; ++offset) {
            uint16_t port = static_cast<uint16_t>(6760 + offset);
            if (!portFree(port))
                continue;

            listening = client->server.start(port);
            break;
        }

        if (!listening)
            return false;

        clients.push_back(std::move(client));
    }

    return true;
}

int Core::run() {
    // Do not let the system slow the feature threads down when Roblox is the
    // front app. This MUST run before NSApplication starts: when an accessory
    // app is created first, macOS delays its thread wakeups to ~100 ms and a
    // later activity request does not undo that.
    static id activity = nil;
    @autoreleasepool {
        activity = [[NSProcessInfo processInfo]
            beginActivityWithOptions:(NSActivityUserInitiated | NSActivityLatencyCritical)
            reason:@"Ardvark external"];
    }

    std::signal(SIGINT, quit);
    std::signal(SIGTERM, quit);

    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];

        __block size_t started = 0;
        __block auto next = std::chrono::steady_clock::time_point{};

        NSTimer* timer = [NSTimer timerWithTimeInterval:0.005 repeats:YES block:^(NSTimer* timer) {
            if (stopping()) {
                for (auto& client : clients) {
                    if (client->fly.joinable())
                        client->fly.join();
                    if (client->freecam.joinable())
                        client->freecam.join();
                    if (client->aim.joinable())
                        client->aim.join();
                }

                [NSApp terminate:nil];
                return;
            }

            auto now = std::chrono::steady_clock::now();

            if (now >= next) {
                auto list = robloxProcesses();
                update(list);

                for (auto& client : clients) {
                    bind(client.get());
                    auto game = active ? gov::game(memory::base()) : 0;

                    if (client->game != game) {
                        client->clear();
                        client->game = game;
                    }
                }

                next = now + std::chrono::seconds(1);
            }

            while (started < clients.size()) {
                auto client = clients[started++].get();
                bind(client);
                features::start();

                std::thread([client] {
                    bind(client);
                    uint64_t epoch = 0;

                    while (true) {
                        if (!ready()) {
                            client->saved.values.clear();
                        } else {
                            if (epoch != client->epoch) {
                                client->saved.values.clear();
                                epoch = client->epoch;
                            }

                            features::update();
                        }

                        std::this_thread::sleep_for(std::chrono::milliseconds(16));
                    }
                }).detach();

                overlay::run(true);
            }

            std::array<pid_t, 160> pressed{};

            for (int code = 0; code < 160; ++code)
                pressed[code] = input::take(code);

            for (const auto& client : clients) {
                tasks::poll(client->calls);
                bind(client.get());

                if (ready()) {
                    input::update();
                    clicktp::run();
                } else {
                    client->input = false;
                    client->inputId = UINT64_MAX;
                    client->click = false;
                }

                if (!input::focused()) {
                    for (auto& down : client->keys)
                        down = false;
                    continue;
                }

                const auto& settings = config::current();
                auto pid = memory::machPid();
                bool jump = features::on(features::Name::Infjump);

                if (!jump)
                    client->keys[49] = false;

                for (int code = 0; code < 128; ++code) {
                    if (code == 49 && !jump)
                        continue;

                    if (pressed[code] == pid)
                        client->keys[code] = true;
                }

                for (const auto& [name, codes] : settings.toggles()) {
                    for (int code : codes) {
                        if (pressed[code] == pid) {
                            bool held = true;
                            for (int other : codes) {
                                if (other != code && !input::held(other)) {
                                    held = false;
                                    break;
                                }
                            }
                            if (held)
                                client->settings->toggle(name);
                            break;
                        }
                    }
                }
            }
        }];

        [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
        [NSApp run];
        [timer invalidate];
        return 0;
    }
}

}

namespace config {

const Data& current() {
    return api::current() ? api::options : settings;
}

}


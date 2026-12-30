#include "dm.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

// Phantom Silent for Phantom Forces (ported from Ardvark):
// rotates the camera "Part" (or the Camera CFrame when there is no Part) to
// look at the target while the trigger is held. A small writer keeps writing
// the rotation because the game resets it during the input frame.

namespace games::phantomforces::features::aimbot {

namespace {

struct Writer {
    std::mutex lock;
    std::condition_variable cv;
    bool active = false;
    std::atomic<bool> started{false};
    std::atomic<bool> clicking{false};
    uptr camera = 0;
    bool isPart = false;
    float matrix[9]{};
};

// never destroyed: a detached worker may still wait on it during app exit
Writer& writer = *new Writer();

bool finite(const visual::Vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

bool lookAt(const visual::Vec3& camera, const visual::Vec3& target, float out[9]) {
    visual::Vec3 forward{target.x - camera.x, target.y - camera.y, target.z - camera.z};
    if (!visual::unit(forward))
        return false;

    visual::Vec3 right{forward.z, 0.0f, -forward.x};
    if (!visual::unit(right))
        right = {1.0f, 0.0f, 0.0f};

    visual::Vec3 up{
        forward.y * right.z - forward.z * right.y,
        forward.z * right.x - forward.x * right.z,
        forward.x * right.y - forward.y * right.x
    };

    out[0] = -right.x;
    out[1] = up.x;
    out[2] = -forward.x;
    out[3] = right.y;
    out[4] = up.y;
    out[5] = -forward.y;
    out[6] = -right.z;
    out[7] = up.z;
    out[8] = -forward.z;
    out[4] = 0.01f;
    return true;
}

void writeRotation(uptr camera, bool isPart, const float matrix[9]) {
    if (!memory::valid(camera))
        return;

    if (isPart) {
        auto primitive = memory::read<uptr>(camera + Offsets::BasePart::Primitive);
        if (!memory::valid(primitive))
            return;
        memory::write(primitive + Offsets::Primitive::Rotation, matrix, 9 * sizeof(float));
    } else {
        memory::write(camera + Offsets::Camera::CFrame, matrix, 9 * sizeof(float));
    }
}

void worker(api::Client* client) {
    while (true) {
        uptr camera = 0;
        bool isPart = false;
        float matrix[9]{};
        {
            std::unique_lock hold(writer.lock);
            writer.cv.wait(hold, [] { return writer.active; });
            camera = writer.camera;
            isPart = writer.isPart;
            std::copy(writer.matrix, writer.matrix + 9, matrix);
        }

        {
            auto handle = std::atomic_load(&client->handle);
            if (handle) {
                memory::use(&handle->target);
                writeRotation(camera, isPart, matrix);
            }
        }

        auto wait = writer.clicking.load() ? std::chrono::milliseconds(1) : std::chrono::milliseconds(10);
        std::this_thread::sleep_for(wait);
    }
}

}

bool silentAim(const visual::Vec3& point, bool clicking) {
    auto client = api::current();
    if (!client)
        return false;

    uptr parent = 0;
    auto workspace = services::WorkspaceService();
    if (memory::valid(workspace)) {
        for (auto child : instance::children(workspace)) {
            if (instance::className(child) == "Camera") {
                parent = child;
                break;
            }
        }
    }
    if (!memory::valid(parent))
        parent = localplayer::camera();
    if (!memory::valid(parent))
        return false;

    uptr camera = 0;
    bool isPart = false;
    for (auto child : instance::children(parent)) {
        if (instance::name(child) == "Part") {
            camera = child;
            isPart = true;
            break;
        }
    }
    if (!memory::valid(camera)) {
        camera = parent;
        isPart = false;
    }

    visual::Vec3 position{};
    if (isPart) {
        auto primitive = memory::read<uptr>(camera + Offsets::BasePart::Primitive);
        if (!memory::valid(primitive) || !memory::read(primitive + Offsets::Primitive::Position, &position, sizeof(position)))
            return false;
    } else if (!memory::read(camera + Offsets::Camera::CFrame + 9 * sizeof(float), &position, sizeof(position))) {
        return false;
    }
    if (!finite(position) || !finite(point))
        return false;

    float matrix[9]{};
    if (!lookAt(position, point, matrix))
        return false;

    writer.clicking.store(clicking);
    {
        std::lock_guard hold(writer.lock);
        writer.camera = camera;
        writer.isPart = isPart;
        std::copy(matrix, matrix + 9, writer.matrix);
        writer.active = true;
    }

    if (!writer.started.exchange(true))
        std::thread(worker, client).detach();
    writer.cv.notify_all();

    writeRotation(camera, isPart, matrix);
    return true;
}

void silentStop() {
    std::lock_guard hold(writer.lock);
    writer.active = false;
    writer.clicking.store(false);
}

}

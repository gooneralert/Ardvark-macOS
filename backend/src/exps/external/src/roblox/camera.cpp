#include "dm.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>

namespace camera {

static visual::Vec3 normalized(visual::Vec3 v) {
    float length = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!std::isfinite(length) || length < 1e-9f)
        return {};
    return {v.x / length, v.y / length, v.z / length};
}

static visual::Vec3 cross(const visual::Vec3& a, const visual::Vec3& b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

static void quaternion(const float m[9], float q[4]) {
    float trace = m[0] + m[4] + m[8];
    if (trace > 0) {
        float scale = std::sqrt(trace + 1.0f) * 2.0f;
        q[0] = scale * 0.25f;
        q[1] = (m[7] - m[5]) / scale;
        q[2] = (m[2] - m[6]) / scale;
        q[3] = (m[3] - m[1]) / scale;
        return;
    }
    int index = 0;
    if (m[4] > m[0]) index = 1;
    if (m[8] > m[index * 3 + index]) index = 2;
    int second = (index + 1) % 3;
    int third = (index + 2) % 3;
    float a = m[index * 3 + index], b = m[second * 3 + second], c = m[third * 3 + third];
    float scale = std::sqrt(std::max(0.0f, 1.0f + a - b - c)) * 2.0f;
    q[0] = (m[third * 3 + second] - m[second * 3 + third]) / scale;
    q[index + 1] = scale * 0.25f;
    q[second + 1] = (m[index * 3 + second] + m[second * 3 + index]) / scale;
    q[third + 1] = (m[index * 3 + third] + m[third * 3 + index]) / scale;
}

// Smoothed game-camera rotation writes, copied from WeirdExt's camera aim.
bool aim(uptr cam, const visual::Vec3& point, float sensitivity) {
    if (!memory::valid(cam))
        return false;

    float frame[12];
    if (!memory::read(cam + Offsets::Camera::CFrame, frame, sizeof(frame)))
        return false;
    for (float value : frame) {
        if (!std::isfinite(value))
            return false;
    }

    visual::Vec3 forward = normalized({point.x - frame[9], point.y - frame[10], point.z - frame[11]});
    if (forward.x == 0 && forward.y == 0 && forward.z == 0)
        return false;

    visual::Vec3 reference = std::fabs(forward.y) > 0.999f ? visual::Vec3{0, 0, 1} : visual::Vec3{0, 1, 0};
    visual::Vec3 right = normalized(cross(forward, reference));
    if (right.x == 0 && right.y == 0 && right.z == 0)
        return false;
    visual::Vec3 up = cross(right, forward);
    visual::Vec3 back{-forward.x, -forward.y, -forward.z};

    float desired[9] = {
        right.x, up.x, back.x,
        right.y, up.y, back.y,
        right.z, up.z, back.z
    };
    float first[4], second[4];
    quaternion(frame, first);
    quaternion(desired, second);
    float dot = first[0] * second[0] + first[1] * second[1] + first[2] * second[2] + first[3] * second[3];
    if (dot < 0) {
        for (float& v : second) v = -v;
        dot = -dot;
    }

    static thread_local auto last = std::chrono::steady_clock::time_point{};
    float gain = aimstep::gain(sensitivity, last);

    float result[4];
    if (dot > 0.9995f) {
        for (int i = 0; i < 4; ++i) result[i] = first[i] + gain * (second[i] - first[i]);
    } else {
        float angle = std::acos(std::min(1.0f, dot));
        float left = std::sin((1.0f - gain) * angle) / std::sin(angle);
        float rightWeight = std::sin(gain * angle) / std::sin(angle);
        for (int i = 0; i < 4; ++i) result[i] = left * first[i] + rightWeight * second[i];
    }
    float qlen = std::sqrt(result[0] * result[0] + result[1] * result[1] + result[2] * result[2] + result[3] * result[3]);
    if (!std::isfinite(qlen) || qlen < 1e-9f)
        return false;
    float w = result[0] / qlen, x = result[1] / qlen, y = result[2] / qlen, z = result[3] / qlen;
    float rotation[9] = {
        1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w),
        2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
        2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)
    };
    return memory::write(cam + Offsets::Camera::CFrame, rotation, sizeof(rotation));
}

}
// i'm sorry about the bullshit comments i made in this code I jst wanted to make a ref to smth ok
// -falrux

#include <cmath>
#include "dm.hpp"

namespace basepart {

// https://create.roblox.com/docs/reference/engine/classes/BasePart
// https://create.roblox.com/docs/reference/engine/classes/TriangleMeshPart
bool isaBasePart(const std::string& name) { // like ``IsA("BasePart:")`` https://create.roblox.com/docs/reference/engine/classes/Object#IsA
    static const char* classes[] = {
        "Part",
        "WedgePart",
        "CornerWedgePart",
        "TrussPart",
        "SpawnLocation",
        "Seat",
        "VehicleSeat",
        "SkateboardPlatform", // i had no clue that this even existed wtf
        "FlagStand",
        "MeshPart",
        "UnionOperation",
        "NegateOperation",
        "IntersectOperation"
    };
    for (auto part : classes) {
        if (name == part)
            return true;
    }
    return false;
}

// part reading yay :pear: :pear: yay pears!! :pear: :pear: :pear: :pear: :pear: #skidded #ilovezeriterats
bool read(uptr part, Data& out, float maxSize) {
    auto primitive = memory::read<uptr>(part + Offsets::BasePart::Primitive);
    if (!memory::valid(primitive))
        return false;

    if (!memory::read(primitive + Offsets::Primitive::Position, &out.pos, sizeof(out.pos)))
        return false;
    if (!memory::read(primitive + Offsets::Primitive::Size, &out.size, sizeof(out.size)))
        return false;
    if (!memory::read(primitive + Offsets::Primitive::Rotation, out.rotation, sizeof(out.rotation)))
        return false;

    float sizes[] = {
        out.size.x,
        out.size.y,
        out.size.z
    };
    for (float value : sizes) {
        if (!std::isfinite(value) || value <= 0 || value > maxSize)
            return false;
    }

    return true;
}

// Ardvark BasePart::SetPosition: write the primitive position, then toggle the
// Validate flag so the engine rebuilds the part from the new position.
bool setPosition(uptr part, const visual::Vec3& pos) {
    if (!memory::valid(part))
        return false;

    auto primitive = memory::read<uptr>(part + Offsets::BasePart::Primitive);
    if (!memory::valid(primitive))
        return false;

    if (!memory::write(primitive + Offsets::Primitive::Position, &pos, sizeof(pos)))
        return false;

    uint8_t validate = 0;
    if (memory::read(primitive + Offsets::Primitive::Validate, &validate, sizeof(validate))) {
        memory::write<uint8_t>(primitive + Offsets::Primitive::Validate, static_cast<uint8_t>(validate ^ 1));
        memory::write<uint8_t>(primitive + Offsets::Primitive::Validate, validate);
    }

    return true;
}

bool color(uptr part, float out[3]) {
    float rgb[3]{};
    if (!memory::valid(part) || !memory::read(part + Offsets::BasePart::Color, rgb, sizeof(rgb)))
        return false;
    if (!std::isfinite(rgb[0]) || !std::isfinite(rgb[1]) || !std::isfinite(rgb[2]))
        return false;
    if (rgb[0] < -0.01f || rgb[0] > 1.01f || rgb[1] < -0.01f || rgb[1] > 1.01f || rgb[2] < -0.01f || rgb[2] > 1.01f)
        return false;
    out[0] = rgb[0];
    out[1] = rgb[1];
    out[2] = rgb[2];
    return true;
}

// local point to world yay :lemon: :lemon: :lemon: :lemon: yay lemonss!! :lemon: :lemon: #skidded 
visual::Vec3 world(const Data& part, const visual::Vec3& point) {
    visual::Vec3 out = part.pos;
    out.x += part.rotation[0] * point.x;
    out.x += part.rotation[1] * point.y;
    out.x += part.rotation[2] * point.z;
    out.y += part.rotation[3] * point.x;
    out.y += part.rotation[4] * point.y;
    out.y += part.rotation[5] * point.z;
    out.z += part.rotation[6] * point.x;
    out.z += part.rotation[7] * point.y;
    out.z += part.rotation[8] * point.z;
    return out;
}

visual::Vec3 local(const Data& part, const visual::Vec3& point) {
    visual::Vec3 offset{
        point.x - part.pos.x,
        point.y - part.pos.y,
        point.z - part.pos.z
    };

    return localVector(part, offset);
}

visual::Vec3 localVector(const Data& part, const visual::Vec3& vector) {
    visual::Vec3 out{};
    out.x = part.rotation[0] * vector.x;
    out.x += part.rotation[3] * vector.y;
    out.x += part.rotation[6] * vector.z;
    out.y = part.rotation[1] * vector.x;
    out.y += part.rotation[4] * vector.y;
    out.y += part.rotation[7] * vector.z;
    out.z = part.rotation[2] * vector.x;
    out.z += part.rotation[5] * vector.y;
    out.z += part.rotation[8] * vector.z;
    return out;
}

void localRotation(const Data& base, const Data& part, float* out) {
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            out[row * 3 + col] = 0;
            for (int i = 0; i < 3; i++)
                out[row * 3 + col] += base.rotation[i * 3 + row] * part.rotation[i * 3 + col];
        }
    }
}

void worldRotation(const Data& base, const Data& part, float* out) {
    for (int row = 0; row < 3; row++) {
        for (int col = 0; col < 3; col++) {
            out[row * 3 + col] = 0;
            for (int i = 0; i < 3; i++)
                out[row * 3 + col] += base.rotation[row * 3 + i] * part.rotation[i * 3 + col];
        }
    }
}

}

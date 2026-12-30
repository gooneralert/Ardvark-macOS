#pragma once
#include <cstddef>
#include <string>

namespace fisch::world {

struct Spot {
    const char* name;
    float x;
    float y;
    float z;
};

extern const Spot islands[];
extern const size_t islandsCount;
extern const Spot points[];
extern const size_t pointsCount;
extern const Spot npcs[];
extern const size_t npcsCount;
extern const Spot spots[];
extern const size_t spotsCount;
extern const char* const mutations[];
extern const size_t mutationsCount;

const Spot* find(const Spot* list, size_t count, const std::string& name);

} // namespace fisch::world

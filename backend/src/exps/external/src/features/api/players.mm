#include "dm.hpp"
#import <Foundation/Foundation.h>
#include <cmath>

namespace api {

static std::pair<int, std::string> playerList() {
    if (!ready())
        return {503, {}};

    auto* client = current();
    auto epoch = client->epoch.load();
    std::vector<PlayerInfo> players;

    auto local = localplayer::get();
    visual::Vec3 localPos{};
    bool gotLocal = memory::valid(local.primitive) &&
        memory::read(local.primitive + Offsets::Primitive::Position, &localPos, sizeof(localPos)) &&
        std::isfinite(localPos.x) && std::isfinite(localPos.y) && std::isfinite(localPos.z);

    auto distanceTo = [&](uintptr_t player, bool isLocal) -> double {
        if (isLocal)
            return gotLocal ? 0.0 : -1.0;
        if (!gotLocal)
            return -1.0;

        auto character = gov::character(player);
        if (!memory::valid(character))
            return -1.0;

        auto root = instance::findFirstChild(character, "HumanoidRootPart");
        if (!memory::valid(root))
            return -1.0;

        auto prim = memory::read<uintptr_t>(root + Offsets::BasePart::Primitive);
        visual::Vec3 pos{};
        if (!memory::valid(prim) || !memory::read(prim + Offsets::Primitive::Position, &pos, sizeof(pos)) ||
            !std::isfinite(pos.x) || !std::isfinite(pos.y) || !std::isfinite(pos.z))
            return -1.0;

        double distance = std::hypot(pos.x - localPos.x, pos.y - localPos.y, pos.z - localPos.z);
        return std::isfinite(distance) ? distance : -1.0;
    };

    std::vector<double> distances;

    for (auto player : gov::players()) {
        auto name = instance::name(player);
        auto displayName = memory::readString(player + Offsets::Player::DisplayName);
        auto id = memory::read<int64_t>(player + Offsets::Player::UserId);

        if (!name.empty() && id > 0) {
            distances.push_back(distanceTo(player, player == local.player));
            players.push_back({std::move(name), std::move(displayName), id});
        }
    }

    loadHeadshots(client, players, epoch);

    @autoreleasepool {
        NSMutableArray* list = [NSMutableArray arrayWithCapacity:players.size()];
        std::lock_guard hold(client->playersLock);

        for (size_t i = 0; i < players.size(); ++i) {
            const auto& player = players[i];
            auto found = client->headshots.find(player.id);
            NSString* image = found == client->headshots.end() ? @"" : [NSString stringWithUTF8String:found->second.c_str()];

            NSMutableDictionary* row = [NSMutableDictionary dictionaryWithDictionary:@{
                @"username": [NSString stringWithUTF8String:player.name.c_str()],
                @"displayName": [NSString stringWithUTF8String:player.displayName.c_str()] ?: @"",
                @"userId": @(player.id),
                @"headshot": image
            }];

            double distance = i < distances.size() ? distances[i] : -1.0;
            if (distance >= 0)
                row[@"distance"] = @(std::round(distance * 10.0) / 10.0);

            [list addObject:row];
        }

        NSData* data = [NSJSONSerialization dataWithJSONObject:list options:0 error:nil];
        if (!data)
            return {500, {}};

        return {200, std::string(static_cast<const char*>(data.bytes), data.length)};
    }
}

std::pair<int, std::string> playerRequest(const std::string& method, const std::string& path, const std::string&) {
    if (path == "players")
        return method == "GET" ? playerList() : std::pair{405, std::string{}};

    return universal::tptoplayer::request(method, path);
}

}

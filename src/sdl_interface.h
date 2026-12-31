#pragma once

#include "lagplayer_plugin.h"

class SdlInterface final : public Interface {
public:
    int run(PlayerControl& player, const LaunchInfo& info) override;
};

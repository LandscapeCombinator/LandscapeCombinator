#pragma once
#include <memory>
#include <string>
#include "Vector2d.h"

class Edge
{
private:
    using spv2d = std::shared_ptr<Vector2d>;
public:
    Edge(spv2d begin, spv2d end);
    spv2d Begin = nullptr;
    spv2d End = nullptr;
    spv2d Norm = nullptr;
    std::string ToString() const;
};

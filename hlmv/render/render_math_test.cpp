#include "render_math.h"

#include <cmath>
#include <cstdio>

namespace {
bool Near(Vec3 a, Vec3 b) { return (a - b).length() < 1e-5f; }
}

int main()
{
    Mat4 model;
    model.translate(3, 4, 5);
    model.rotate(90, 0, 0, 1);
    model.scale(2, 3, 4);
    const Vec3 local{1, 2, 3};
    const auto world = model.map(local);
    if (!Near(world, {-3, 6, 17}) || !Near(model.mapVector(local), {-6, 2, 12}) ||
        !Near(model.inverted().map(world), local))
    {
        std::fputs("Unexpected affine transform or inverse\n", stderr);
        return 1;
    }

    Mat4 view, projection;
    view.lookAt({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
    projection.frustum(-1, 1, -1, 1, 1, 10);
    if (!Near(view.map({0, 0, 0}), {0, 0, -5}) ||
        !Near((projection * view).map({1, 1, 4}), {1, 1, -1}) ||
        !Near((projection * view).map({0, 0, -5}), {0, 0, 1}))
    {
        std::fputs("Unexpected camera or clip transform\n", stderr);
        return 1;
    }
}

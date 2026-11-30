#include "render_math.h"

#include <cmath>
#include <cstdio>

namespace {
bool Near(const Vector &a, const Vector &b) { return (a - b).Length() < 1e-5f; }
}

int main()
{
    InitHlmvMath();
    VMatrix translation, rotation, scale;
    MatrixBuildTranslation(translation, 3, 4, 5);
    MatrixBuildRotationAboutAxis(rotation, {0, 0, 1}, 90);
    MatrixBuildScale(scale, 2, 3, 4);
    const auto model = translation * rotation * scale;
    const Vector local{1, 2, 3};
    const auto world = VectorTransform(local, model.As3x4());
    if (!Near(world, {-3, 6, 17}) || !Near(VectorRotate(local, model.As3x4()), {-6, 2, 12}) ||
        !Near(VectorTransform(world, InverseAffine(model.As3x4())), local))
    {
        std::fputs("Unexpected affine transform or inverse\n", stderr);
        return 1;
    }

    const auto view = ViewerLookAt({0, 0, 5}, {0, 0, 0}, {0, 1, 0});
    VMatrix projection;
    MatrixBuildPerspectiveX(projection, 90, 1, 1, 10);
    const auto source = projection * VMatrix(view);
    const auto gl = OpenGLClipTranspose(source);
    const auto project = [](const VMatrix &matrix, const Vector &point) {
        Vector4D clip;
        matrix.V4Mul(WithW(point, 1), clip);
        return clip.AsVector3D() / clip.w;
    };
    if (!Near(VectorTransform({0, 0, 0}, view), {0, 0, -5}) ||
        !Near(project(source, {1, 1, 4}), {1, 1, 0}) ||
        !Near(project(gl.Transpose(), {1, 1, 4}), {1, 1, -1}) ||
        !Near(project(gl.Transpose(), {0, 0, -5}), {0, 0, 1}))
    {
        std::fputs("Unexpected camera or clip transform\n", stderr);
        return 1;
    }
}

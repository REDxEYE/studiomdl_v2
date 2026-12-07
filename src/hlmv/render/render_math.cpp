#include "render_math.h"

void InitHlmvMath()
{
    static const bool initialized = [] {
        if (!s_bMathlibInitialized)
            MathLib_Init();
        return true;
    }();
    (void)initialized;
}

matrix3x4_t InverseAffine(const matrix3x4_t &transform)
{
    // MDL transforms can have scale; MatrixInvert(matrix3x4_t) assumes orthonormal axes.
    VMatrix inverse;
    if (!VMatrix(transform).InverseGeneral(inverse))
        return g_MatrixIdentity;
    return inverse.As3x4();
}

matrix3x4_t ViewerLookAt(const Vector &eye, const Vector &target, const Vector &up)
{
    const auto forward = (target - eye).Normalized();
    const auto side = CrossProduct(forward, up).Normalized();
    const auto vertical = CrossProduct(side, forward);
    return {side.x, side.y, side.z, -DotProduct(side, eye),
            vertical.x, vertical.y, vertical.z, -DotProduct(vertical, eye),
            -forward.x, -forward.y, -forward.z, DotProduct(forward, eye)};
}

VMatrix OpenGLClipTranspose(const VMatrix &source)
{
    auto gl = source.Transpose();
    for (int col = 0; col < 4; ++col)
        gl[col][2] = 2.f * source[2][col] - source[3][col];
    return gl;
}

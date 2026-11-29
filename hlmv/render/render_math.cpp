#include "render_math.h"

void Mat4::lookAt(Vec3 eye, Vec3 target, Vec3 up)
{
    const auto forward = (target - eye).normalized();
    const auto side = Vec3::crossProduct(forward, up).normalized();
    up = Vec3::crossProduct(side, forward);
    *this = *this * Mat4(side.x(), side.y(), side.z(), -Vec3::dotProduct(side, eye),
                         up.x(), up.y(), up.z(), -Vec3::dotProduct(up, eye),
                         -forward.x(), -forward.y(), -forward.z(), Vec3::dotProduct(forward, eye),
                         0, 0, 0, 1);
}

void Mat4::frustum(float left, float right, float bottom, float top, float near, float far)
{
    if (left == right || bottom == top || near == far)
        return;
    const float w = right - left, h = top - bottom, d = far - near;
    *this = *this * Mat4(2 * near / w, 0, (right + left) / w, 0,
                         0, 2 * near / h, (top + bottom) / h, 0,
                         0, 0, -(near + far) / d, -2 * near * far / d,
                         0, 0, -1, 0);
}

Mat4 Mat4::inverted() const
{
    // All inversions in the viewer are affine (attachment and bone transforms).
    const auto x = column(0).toVector3D(), y = column(1).toVector3D(), z = column(2).toVector3D();
    const auto normal = Vec3::crossProduct(y, z);
    const auto det = Vec3::dotProduct(x, normal);
    if (det == 0.f)
        return {};
    const auto a = normal / det, b = Vec3::crossProduct(z, x) / det, c = Vec3::crossProduct(x, y) / det;
    const auto t = column(3).toVector3D();
    return Mat4(a.x(), a.y(), a.z(), -Vec3::dotProduct(a, t),
                b.x(), b.y(), b.z(), -Vec3::dotProduct(b, t),
                c.x(), c.y(), c.z(), -Vec3::dotProduct(c, t),
                0, 0, 0, 1);
}

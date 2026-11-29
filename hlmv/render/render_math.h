#pragma once

#include <cmath>
#include <cstdint>
#include <numbers>

constexpr float degreesToRadians(float x) { return x * (std::numbers::pi_v<float> / 180.f); }
constexpr float radiansToDegrees(float x) { return x * (180.f / std::numbers::pi_v<float>); }

struct RenderColor {
    std::uint8_t r{}, g{}, b{}, a{255};
    constexpr int red() const { return r; }
    constexpr int green() const { return g; }
    constexpr int blue() const { return b; }
    constexpr int alpha() const { return a; }
    constexpr float redF() const { return r / 255.f; }
    constexpr float greenF() const { return g / 255.f; }
    constexpr float blueF() const { return b / 255.f; }
    constexpr bool operator==(const RenderColor&) const = default;
};

struct Vec2 {
    float u{}, v{};
    constexpr float x() const { return u; }
    constexpr float y() const { return v; }
};

struct Vec3 {
    float v[3]{};
    constexpr Vec3() = default;
    constexpr Vec3(float x, float y, float z) : v{x, y, z} {}
    constexpr float x() const { return v[0]; }
    constexpr float y() const { return v[1]; }
    constexpr float z() const { return v[2]; }
    constexpr void setX(float x) { v[0] = x; }
    constexpr void setY(float y) { v[1] = y; }
    constexpr void setZ(float z) { v[2] = z; }
    constexpr float& operator[](int i) { return v[i]; }
    constexpr float operator[](int i) const { return v[i]; }
    constexpr bool operator==(const Vec3& rhs) const { return x() == rhs.x() && y() == rhs.y() && z() == rhs.z(); }
    constexpr Vec3 operator+(Vec3 rhs) const { return {x()+rhs.x(), y()+rhs.y(), z()+rhs.z()}; }
    constexpr Vec3 operator-(Vec3 rhs) const { return {x()-rhs.x(), y()-rhs.y(), z()-rhs.z()}; }
    constexpr Vec3 operator-() const { return {-x(), -y(), -z()}; }
    constexpr Vec3 operator*(float s) const { return {x()*s, y()*s, z()*s}; }
    constexpr Vec3 operator/(float s) const { return {x()/s, y()/s, z()/s}; }
    friend constexpr Vec3 operator*(float s, Vec3 v) { return v*s; }
    constexpr Vec3& operator+=(Vec3 v) { return *this = *this + v; }
    constexpr Vec3& operator-=(Vec3 v) { return *this = *this - v; }
    constexpr Vec3& operator*=(float s) { return *this = *this * s; }
    constexpr Vec3& operator/=(float s) { return *this = *this / s; }
    static constexpr float dotProduct(Vec3 a, Vec3 b) { return a.x()*b.x() + a.y()*b.y() + a.z()*b.z(); }
    static constexpr Vec3 crossProduct(Vec3 a, Vec3 b) {
        return {a.y()*b.z()-a.z()*b.y(), a.z()*b.x()-a.x()*b.z(), a.x()*b.y()-a.y()*b.x()};
    }
    constexpr float lengthSquared() const { return dotProduct(*this, *this); }
    float length() const { return std::sqrt(lengthSquared()); }
    Vec3 normalized() const { const auto l = length(); return l > 0.f ? *this/l : Vec3{}; }
    void normalize() { *this = normalized(); }
    constexpr bool isNull() const { return *this == Vec3{}; }
};

struct Vec4 {
    float v[4]{};
    constexpr Vec4() = default;
    constexpr Vec4(float x, float y, float z, float w) : v{x, y, z, w} {}
    constexpr Vec4(Vec3 xyz, float w) : Vec4(xyz.x(), xyz.y(), xyz.z(), w) {}
    constexpr float x() const { return v[0]; }
    constexpr float y() const { return v[1]; }
    constexpr float z() const { return v[2]; }
    constexpr float w() const { return v[3]; }
    constexpr void setX(float x) { v[0] = x; }
    constexpr void setY(float y) { v[1] = y; }
    constexpr void setZ(float z) { v[2] = z; }
    constexpr void setW(float w) { v[3] = w; }
    constexpr float& operator[](int i) { return v[i]; }
    constexpr float operator[](int i) const { return v[i]; }
    constexpr Vec3 toVector3D() const { return {x(), y(), z()}; }
    constexpr Vec4 operator+(Vec4 a) const { return {x()+a.x(), y()+a.y(), z()+a.z(), w()+a.w()}; }
    constexpr Vec4 operator-(Vec4 a) const { return {x()-a.x(), y()-a.y(), z()-a.z(), w()-a.w()}; }
    constexpr Vec4 operator-() const { return {-x(), -y(), -z(), -w()}; }
    constexpr Vec4 operator*(Vec4 a) const { return {x()*a.x(), y()*a.y(), z()*a.z(), w()*a.w()}; }
    constexpr Vec4 operator*(float a) const { return {x()*a, y()*a, z()*a, w()*a}; }
    friend constexpr Vec4 operator*(float s, Vec4 v) { return v*s; }
    constexpr Vec4 operator/(float s) const { return {x()/s, y()/s, z()/s, w()/s}; }
    constexpr Vec4& operator+=(Vec4 a) { return *this = *this + a; }
};

struct Quat {
    float w = 1.f;
    Vec3 v;
    constexpr Quat() = default;
    constexpr Quat(float w, float x, float y, float z) : w(w), v(x,y,z) {}
    constexpr Quat(float w, Vec3 v) : w(w), v(v) {}
    constexpr float lengthSquared() const { return w*w + v.lengthSquared(); }
    Quat normalized() const { const float l = std::sqrt(lengthSquared()); return l > 0.f ? Quat(w/l, v/l) : Quat{}; }
    static Quat fromAxisAndAngle(Vec3 axis, float degrees) {
        const float h = degreesToRadians(degrees) * .5f;
        return {std::cos(h), axis.normalized() * std::sin(h)};
    }
    static Quat fromAxisAndAngle(float x, float y, float z, float degrees) { return fromAxisAndAngle({x,y,z}, degrees); }
    constexpr Quat operator*(Quat q) const {
        return {w*q.w - Vec3::dotProduct(v,q.v), w*q.v + q.w*v + Vec3::crossProduct(v,q.v)};
    }
    constexpr Vec3 rotatedVector(Vec3 p) const {
        const auto t = 2.f * Vec3::crossProduct(v, p);
        return p + w*t + Vec3::crossProduct(v, t);
    }
};

// Column-major storage for GL; construction and indexing use row, column order.
class Mat4 {
public:
    constexpr Mat4() = default;
    constexpr Mat4(float a, float b, float c, float d, float e, float f, float g, float h,
                   float i, float j, float k, float l, float m, float n, float o, float p)
        : columns{a,e,i,m, b,f,j,n, c,g,k,o, d,h,l,p} {}
    constexpr float operator()(int r, int c) const { return columns[4*c+r]; }
    constexpr float& operator()(int r, int c) { return columns[4*c+r]; }
    constexpr const float* constData() const { return columns; }
    constexpr float* data() { return columns; }
    constexpr Vec4 row(int r) const { return {(*this)(r,0), (*this)(r,1), (*this)(r,2), (*this)(r,3)}; }
    constexpr Vec4 column(int c) const { return {(*this)(0,c), (*this)(1,c), (*this)(2,c), (*this)(3,c)}; }
    constexpr void setToIdentity() { *this = {}; }
    constexpr Vec4 operator*(Vec4 v) const {
        return column(0)*v.x() + column(1)*v.y() + column(2)*v.z() + column(3)*v.w();
    }
    constexpr Mat4 operator*(const Mat4& m) const {
        Mat4 result;
        for (int c = 0; c < 4; ++c) {
            const auto v = *this * m.column(c);
            for (int r = 0; r < 4; ++r)
                result(r,c) = v[r];
        }
        return result;
    }
    constexpr Vec3 map(Vec3 v) const {
        const auto p = *this * Vec4(v, 1);
        return p.w() == 1.f ? p.toVector3D() : p.toVector3D() / p.w();
    }
    constexpr Vec3 mapVector(Vec3 v) const { return (*this * Vec4(v, 0)).toVector3D(); }
    Mat4 inverted() const;
    constexpr void translate(Vec3 v) {
        const auto p = *this * Vec4(v, 1);
        for (int r = 0; r < 4; ++r)
            (*this)(r, 3) = p[r];
    }
    constexpr void translate(float x, float y, float z = 0.f) { translate({x,y,z}); }
    constexpr void scale(float x, float y, float z = 1.f) {
        for (int r = 0; r < 4; ++r) {
            (*this)(r,0) *= x;
            (*this)(r,1) *= y;
            (*this)(r,2) *= z;
        }
    }
    constexpr void rotate(Quat q) {
        const auto x = q.rotatedVector({1,0,0}), y = q.rotatedVector({0,1,0}), z = q.rotatedVector({0,0,1});
        *this = *this * Mat4(x.x(),y.x(),z.x(),0, x.y(),y.y(),z.y(),0, x.z(),y.z(),z.z(),0, 0,0,0,1);
    }
    void rotate(float degrees, float x, float y, float z) { rotate(Quat::fromAxisAndAngle(x,y,z,degrees)); }
    void lookAt(Vec3 eye, Vec3 target, Vec3 up);
    void frustum(float left, float right, float bottom, float top, float near, float far);

private:
    float columns[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
};

static_assert(sizeof(RenderColor) == 4);
static_assert(sizeof(Vec4) == sizeof(float) * 4);
static_assert((Mat4{} * Vec4(1, 2, 3, 4)).w() == 4);

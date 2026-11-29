#pragma once

#include "render_math.h"

#include <QColor>
#include <QStringList>
#include <QVector3D>
#include <string>
#include <string_view>
#include <vector>

inline QString ToQt(std::string_view value) { return QString::fromUtf8(value.data(), qsizetype(value.size())); }
inline QStringList ToQt(const std::vector<std::string> &values)
{
    QStringList result;
    result.reserve(qsizetype(values.size()));
    for (const auto &value : values)
        result.append(ToQt(value));
    return result;
}
inline QColor ToQt(RenderColor color) { return QColor(color.r, color.g, color.b, color.a); }
inline QVector3D ToQt(Vec3 vector) { return QVector3D(vector.x(), vector.y(), vector.z()); }
inline std::string FromQt(const QString &value) { return value.toStdString(); }
inline RenderColor FromQt(const QColor &color)
{
    return {std::uint8_t(color.red()), std::uint8_t(color.green()), std::uint8_t(color.blue()), std::uint8_t(color.alpha())};
}
inline Vec3 FromQt(const QVector3D &vector) { return {vector.x(), vector.y(), vector.z()}; }

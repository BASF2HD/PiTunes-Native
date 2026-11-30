#pragma once
#include <QJsonObject>

namespace PiTunes {
// Fast, local snapshot. Graphics capabilities come from the live rendering API.
// No device selection is based on a GPU family allowlist.
QJsonObject systemCapabilities();
bool isSoftwareGraphicsRenderer(const QString &name);
}

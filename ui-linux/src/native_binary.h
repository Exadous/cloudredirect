#pragma once

#include <QFile>
#include <QString>

namespace NativeBinary {

// Values returned by architecture(); 0 means unknown or unsupported.
constexpr int X86 = 32;
constexpr int X86_64 = 64;
constexpr int Arm64 = 183;  // ELF machine EM_AARCH64

// Identify a complete, little-endian ELF header of a Steam client architecture.
inline int architecture(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    const QByteArray header = file.read(64);
    if (header.size() < 52 || header.left(4) != QByteArray("\x7f" "ELF", 4) ||
        header[5] != 1 || header[6] != 1)
        return 0;
    const auto machine = static_cast<unsigned char>(header[18]) |
                         (static_cast<unsigned char>(header[19]) << 8);
    if (header[4] == 1 && machine == 3)
        return X86;
    if (header.size() == 64 && header[4] == 2 && machine == 62)
        return X86_64;
    if (header.size() == 64 && header[4] == 2 && machine == 183)
        return Arm64;
    return 0;
}

inline bool compatible(const QString &binary, const QString &target)
{
    const int targetArchitecture = architecture(target);
    return targetArchitecture != 0 && architecture(binary) == targetArchitecture;
}

} // namespace NativeBinary

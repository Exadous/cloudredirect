#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace SteamLauncher
{
    enum class State { Unsupported, NeedsRepair, Configured };

    // Edit only a recognized start file: Headcrab's steam.sh wrapper, a shell
    // file that exports SLSsteam's LD_AUDIT (gamescope session, ~/.local/bin
    // wrapper) or a steam.desktop entry that sets it through env.
    State inspect(const QString &path, const QString &library);
    bool repair(const QString &path, const QString &library);
    bool remove(const QString &path, const QString &library);

    // Start files that load SLSsteam outside Headcrab's steam.sh, as set up
    // on ArmadaOS: game mode session, desktop wrapper and menu entry.
    QStringList sessionFiles(const QString &home, const QString &configHome, const QString &dataHome);

    // All files together: Unsupported if any one is.
    State inspect(const QStringList &paths, const QString &library);
    bool repair(const QStringList &paths, const QString &library);
    bool remove(const QStringList &paths, const QString &library);
}

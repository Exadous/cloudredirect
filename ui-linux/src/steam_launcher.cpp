#include "steam_launcher.h"
#include "utils.h"

#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryFile>
#include <cstdio>
#include <unistd.h>

namespace
{
const QByteArray beginMarker = "# BEGIN CloudRedirect preload\n";
const QByteArray endMarker = "# END CloudRedirect preload\n";
const QByteArray originalPrefix = "# CloudRedirect original: ";

struct Launcher
{
    QString path;
    QByteArray current;
    QByteArray original;
    QByteArray configured;
    bool managed = false;
    bool headcrabConfigured = false;
};

QByteArray preloadBlock(const QString &library, const QByteArray &legacy)
{
    QByteArray quoted = QFile::encodeName(library);
    quoted.replace("'", "'\\''");
    QByteArray block = beginMarker;
    if (!legacy.isEmpty())
        block += originalPrefix + legacy + '\n';
    block += "_cloudredirect_so='" + quoted + "'\n";
    block += "if [ -r \"$_cloudredirect_so\" ]; then\n"
             "    case \":${LD_PRELOAD// /:}:\" in\n"
             "        *\":$_cloudredirect_so:\"*) ;;\n"
             "        *) export LD_PRELOAD=\"$_cloudredirect_so${LD_PRELOAD:+:$LD_PRELOAD}\" ;;\n"
             "    esac\n"
             "fi\n"
             "unset _cloudredirect_so\n";
    return block + endMarker;
}

// Reads a start file we may edit: a regular file of this user, not a symlink.
bool readFile(Launcher &launcher, const QString &path, const QString &library)
{
    if (path.isEmpty()) return false;
    const QFileInfo requested(path);
    if (requested.isSymLink()) return false;
    launcher.path = requested.canonicalFilePath();
    QFile file(launcher.path);
    if (launcher.path.isEmpty() || !QFileInfo(file).isFile() || QFileInfo(file).ownerId() != geteuid() ||
        !file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024)
        return false;
    launcher.current = file.readAll();
    launcher.managed = launcher.current.contains("# BEGIN CloudRedirect preload") ||
        launcher.current.contains("# END CloudRedirect preload");
    return !library.contains(QRegularExpression(QStringLiteral("[:\\s]"))) &&
        !launcher.current.contains('\0');
}

// Strips our managed block from launcher.original. False if the block was
// edited by hand, so it is neither rewritten nor removed.
bool stripManagedBlock(Launcher &launcher, const QString &library)
{
    const qsizetype begin = launcher.current.indexOf("# BEGIN CloudRedirect preload");
    launcher.managed = begin >= 0 || launcher.current.contains("# END CloudRedirect preload");
    launcher.original = launcher.current;
    if (launcher.managed) {
        const qsizetype end = launcher.current.indexOf(endMarker, begin);
        if (begin < 0 || end < 0 || (begin != 0 && launcher.current[begin - 1] != '\n'))
            return false;
        const qsizetype content = begin + beginMarker.size();
        QByteArray legacy;
        if (launcher.current.mid(content).startsWith(originalPrefix)) {
            const qsizetype start = content + originalPrefix.size();
            const qsizetype lineEnd = launcher.current.indexOf('\n', start);
            if (lineEnd < 0 || lineEnd > end)
                return false;
            legacy = launcher.current.mid(start, lineEnd - start);
        }
        const qsizetype size = end + endMarker.size() - begin;
        if (launcher.current.mid(begin, size) != preloadBlock(library, legacy))
            return false;
        launcher.original.replace(begin, size, legacy.isEmpty() ? QByteArray() : legacy + '\n');
    }
    return true;
}

constexpr auto handExport = "export LD_PRELOAD=\"$HOME/.local/share/CloudRedirect/cloud_redirect.so\"";

// Headcrab's CloudRedirect wrapper quotes the variable, the normal one doesn't.
bool isExport(const QByteArray &line, const QByteArray &name, const QByteArray &variable)
{
    const QByteArray start = "echo \"Loaded " + name + "\" & export ";
    return line == start + variable + " &> /dev/null" || line == start + '"' + variable + "\" &> /dev/null";
}

Launcher readHeadcrabWrapper(const QString &path, const QString &library)
{
    Launcher launcher;
    if (!readFile(launcher, path, library) || !launcher.current.startsWith("#!/usr/bin/env bash\n") ||
        !stripManagedBlock(launcher, library))
        return launcher;

    auto lines = launcher.original.split('\n');
    if (!lines.contains("    STEAM_CLIENT=\"$HOME/.steam/steam/client.sh\"") ||
        (!lines.contains("    INJECT_SLS=\"LD_AUDIT=$HOME/.local/share/SLSsteam/SLSsteam.so\"") &&
         !lines.contains("    INJECT_SLS=\"LD_AUDIT=$HOME/.local/share/SLSsteam/library-inject.so:$HOME/.local/share/SLSsteam/SLSsteam.so\"")))
        return launcher;

    constexpr auto legacyDefinition = "INJECT_CR=\"LD_PRELOAD=$HOME/.local/share/CloudRedirect/cloud_redirect.so\"";
    qsizetype anchor = -1, legacyLine = -1;
    int definitions = 0, handLines = 0;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        if (line == "source $STEAM_CLIENT \"$@\" &> /dev/null" ||
            line == "source \"$STEAM_CLIENT\" \"$@\" &> /dev/null") {
            if (anchor >= 0) return launcher;
            anchor = i;
        } else if (line == legacyDefinition) {
            ++definitions;
        } else if (isExport(line, "CloudRedirect", "$INJECT_CR") && legacyLine < 0) {
            legacyLine = i;
        } else if (line == handExport && anchor < 0) {
            ++handLines;
        } else if (line.contains("LD_PRELOAD") || line.contains("INJECT_CR") ||
                   line.contains("cloud_redirect.so")) {
            return launcher;
        }
    }
    // A line added by hand already loads the library.
    if (handLines > 0) {
        if (handLines == 1 && anchor >= 0 && legacyLine < 0 && !launcher.managed)
            launcher.headcrabConfigured = library == realHomePath() + "/.local/share/CloudRedirect/cloud_redirect.so";
        return launcher;
    }
    const qsizetype audit = legacyLine >= 0 ? anchor - 2 : anchor - 1;
    if (audit < 0 || !isExport(lines[audit].trimmed(), "SLSsteam", "$INJECT_SLS") ||
        (legacyLine >= 0 ? definitions != 1 || legacyLine != anchor - 1 : definitions != 0))
        return launcher;

    // Headcrab already manages this wrapper. An existing Preview 4 block
    // still goes through the managed path so removal can restore its source.
    if (!launcher.managed && legacyLine >= 0) {
        launcher.headcrabConfigured = library == realHomePath() + "/.local/share/CloudRedirect/cloud_redirect.so";
        return launcher;
    }

    if (legacyLine >= 0)
        lines[legacyLine] = preloadBlock(library, lines[legacyLine]).chopped(1);
    else
        lines.insert(anchor, preloadBlock(library, {}).chopped(1));
    launcher.configured = lines.join('\n');
    if (launcher.managed && launcher.configured != launcher.current)
        launcher.configured.clear();
    return launcher;
}

const QByteArray slsAuditExports[] = {
    "export LD_AUDIT=\"$HOME/.local/share/SLSsteam/SLSsteam.so\"",
    "export LD_AUDIT=\"$HOME/.local/share/SLSsteam/library-inject.so:$HOME/.local/share/SLSsteam/SLSsteam.so\"",
};

// A shell file that exports SLSsteam's LD_AUDIT for Steam: a gamescope
// session file (sessions.d/steam, sourced by bash) or a ~/.local/bin/steam
// wrapper. Our block goes right after the LD_AUDIT export.
Launcher readShellExport(const QString &path, const QString &library)
{
    Launcher launcher;
    if (!readFile(launcher, path, library))
        return launcher;
    if (launcher.current.startsWith("#!") &&
        !launcher.current.startsWith("#!/usr/bin/bash\n") && !launcher.current.startsWith("#!/bin/bash\n") &&
        !launcher.current.startsWith("#!/usr/bin/env bash\n"))
        return launcher;
    if (!stripManagedBlock(launcher, library))
        return launcher;

    auto lines = launcher.original.split('\n');
    qsizetype audit = -1;
    int legacyLines = 0;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        if (line == slsAuditExports[0] || line == slsAuditExports[1]) {
            if (audit >= 0) return launcher;
            audit = i;
        } else if (line == handExport) {
            ++legacyLines;
        } else if (line.contains("LD_PRELOAD") || line.contains("cloud_redirect.so")) {
            return launcher;
        }
    }
    if (audit < 0 || legacyLines > 1)
        return launcher;

    // A line added by hand (or by another tool) already loads the library.
    if (legacyLines == 1) {
        if (!launcher.managed)
            launcher.headcrabConfigured = library == realHomePath() + "/.local/share/CloudRedirect/cloud_redirect.so";
        return launcher;
    }

    lines.insert(audit + 1, preloadBlock(library, {}).chopped(1));
    launcher.configured = lines.join('\n');
    if (launcher.managed && launcher.configured != launcher.current)
        launcher.configured.clear();
    return launcher;
}

// A menu entry that starts Steam through "Exec=env LD_AUDIT=.../SLSsteam.so ...".
// LD_PRELOAD=<library> goes right after the LD_AUDIT assignment.
Launcher readDesktopEntry(const QString &path, const QString &library)
{
    Launcher launcher;
    if (!readFile(launcher, path, library) || !launcher.current.startsWith("[Desktop Entry]\n"))
        return launcher;

    auto lines = launcher.current.split('\n');
    qsizetype exec = -1;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QByteArray &line = lines[i];
        if (line.startsWith("Exec=") && line.contains("SLSsteam")) {
            if (exec >= 0) return launcher;
            exec = i;
        } else if (line.contains("LD_PRELOAD") || line.contains("cloud_redirect.so")) {
            return launcher;
        }
    }
    if (exec < 0 || !lines[exec].startsWith("Exec=env "))
        return launcher;

    QList<QByteArray> tokens = lines[exec].mid(5).split(' ');
    const QByteArray preload = "LD_PRELOAD=" + QFile::encodeName(library);
    qsizetype audit = -1, ours = -1, command = -1;
    for (qsizetype i = 1; i < tokens.size(); ++i) {
        const QByteArray &token = tokens[i];
        if (token.isEmpty() || !token.contains('=')) {
            command = i;
            break;
        }
        if (token.startsWith("LD_AUDIT=") && token.endsWith("/SLSsteam/SLSsteam.so")) {
            if (audit >= 0) return launcher;
            audit = i;
        } else if (token == preload) {
            if (ours >= 0) return launcher;
            ours = i;
        } else if (token.startsWith("LD_PRELOAD=")) {
            return launcher;
        }
    }
    if (audit < 0 || command < 0)
        return launcher;
    for (qsizetype i = command; i < tokens.size(); ++i) {
        if (tokens[i].contains("LD_PRELOAD") || tokens[i].contains("cloud_redirect.so"))
            return launcher;
    }

    launcher.managed = ours >= 0;
    if (launcher.managed) {
        launcher.configured = launcher.current;
        tokens.removeAt(ours);
        lines[exec] = "Exec=" + tokens.join(' ');
        launcher.original = lines.join('\n');
    } else {
        launcher.original = launcher.current;
        tokens.insert(audit + 1, preload);
        lines[exec] = "Exec=" + tokens.join(' ');
        launcher.configured = lines.join('\n');
    }
    return launcher;
}

Launcher readLauncher(const QString &path, const QString &library)
{
    if (path.endsWith(QStringLiteral(".desktop")))
        return readDesktopEntry(path, library);
    if (path.endsWith(QStringLiteral("/steam.sh")))
        return readHeadcrabWrapper(path, library);
    return readShellExport(path, library);
}

bool replaceLauncher(const Launcher &launcher, const QByteArray &contents)
{
    if (contents == launcher.current)
        return true;

    // Headcrab marks steam.sh read-only. Replace it atomically and retain its
    // mode, without making the original writable or changing symlinks.
    QFile file(launcher.path);
    QTemporaryFile replacement(launcher.path + ".cloudredirect-XXXXXX");
    if (!file.open(QIODevice::ReadOnly) || !replacement.open() ||
        replacement.write(contents) != contents.size() || !replacement.flush() ||
        ::fsync(replacement.handle()) != 0 ||
        !replacement.setPermissions(file.permissions()) ||
        file.readAll() != launcher.current)
        return false;
    replacement.close();
    if (::rename(QFile::encodeName(replacement.fileName()).constData(),
                 QFile::encodeName(launcher.path).constData()) != 0)
        return false;
    replacement.setAutoRemove(false);
    return true;
}
}

SteamLauncher::State SteamLauncher::inspect(const QString &path, const QString &library)
{
    const auto launcher = readLauncher(path, library);
    if (launcher.headcrabConfigured) return State::Configured;
    if (launcher.configured.isEmpty()) return State::Unsupported;
    return launcher.managed ? State::Configured : State::NeedsRepair;
}

bool SteamLauncher::repair(const QString &path, const QString &library)
{
    const auto launcher = readLauncher(path, library);
    return launcher.headcrabConfigured ||
        (!launcher.configured.isEmpty() && replaceLauncher(launcher, launcher.configured));
}

bool SteamLauncher::remove(const QString &path, const QString &library)
{
    const auto launcher = readLauncher(path, library);
    return !launcher.managed ||
        (!launcher.configured.isEmpty() && replaceLauncher(launcher, launcher.original));
}

QStringList SteamLauncher::sessionFiles(const QString &home, const QString &configHome, const QString &dataHome)
{
    const QStringList candidates = {
        configHome + "/gamescope-session-plus/sessions.d/steam",
        home + "/.local/bin/steam",
        dataHome + "/applications/steam.desktop",
    };
    QStringList found;
    for (const QString &path : candidates) {
        QFile f(path);
        if (QFileInfo(f).isFile() && f.open(QIODevice::ReadOnly) && f.size() <= 256 * 1024 &&
            f.readAll().contains("SLSsteam"))
            found.append(path);
    }
    return found;
}

SteamLauncher::State SteamLauncher::inspect(const QStringList &paths, const QString &library)
{
    if (paths.isEmpty()) return State::Unsupported;
    State state = State::Configured;
    for (const QString &path : paths) {
        const State one = inspect(path, library);
        if (one == State::Unsupported) return State::Unsupported;
        if (one == State::NeedsRepair) state = State::NeedsRepair;
    }
    return state;
}

bool SteamLauncher::repair(const QStringList &paths, const QString &library)
{
    if (inspect(paths, library) == State::Unsupported) return false;
    bool ok = true;
    for (const QString &path : paths)
        ok = repair(path, library) && ok;
    return ok;
}

bool SteamLauncher::remove(const QStringList &paths, const QString &library)
{
    bool ok = true;
    for (const QString &path : paths)
        ok = remove(path, library) && ok;
    return ok;
}


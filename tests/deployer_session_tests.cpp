// Setup on ArmadaOS: Steam starts without Headcrab's steam.sh (which may still
// exist), and SLSsteam is loaded by the gamescope session file, a
// ~/.local/bin/steam wrapper and steam.desktop. All of them get the library.
#include "deployer.h"
#include "steam_launcher.h"
#include "utils.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); return 1; \
} } while (false)

static bool writeFile(const QString &path, const QByteArray &data)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.flush();
}

static QByteArray readFile(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    CHECK(dir.isValid());
    const QString home = dir.path();
    const QString data = dir.filePath(".local/share");
    const QString config = dir.filePath(".config");
    qputenv("HOME", home.toUtf8());
    qputenv("HOST_HOME", home.toUtf8());
    qputenv("XDG_DATA_HOME", data.toUtf8());
    qputenv("XDG_CONFIG_HOME", config.toUtf8());
    // No kbuildsycoca6 on PATH: the test must not rebuild the real menu cache.
    qputenv("PATH", dir.filePath("no-tools").toUtf8());
    const QString so = dir.filePath("bundled.so");
    const QString cli = dir.filePath("bundled-cli");
    qputenv("CR_BUNDLED_SO", so.toUtf8());
    qputenv("CR_BUNDLED_CLI", cli.toUtf8());
    QCoreApplication app(argc, argv);

    QByteArray library(200000, '\0');
    library.replace(0, 7, QByteArray::fromHex("7f454c46020101"));
    library[18] = static_cast<char>(183); // EM_AARCH64
    library.append("2.9.1+abcdef0");
    const QByteArray elf = library.left(64);
    CHECK(writeFile(data + "/SLSsteam/SLSsteam.so", elf));
    CHECK(writeFile(cli, elf));
    CHECK(writeFile(so, library));

    const QString session = config + "/gamescope-session-plus/sessions.d/steam";
    const QString wrapper = home + "/.local/bin/steam";
    const QString entry = data + "/applications/steam.desktop";
    const QByteArray sessionText = "export LD_AUDIT=\"$HOME/.local/share/SLSsteam/SLSsteam.so\"\n";
    const QByteArray wrapperText =
        "#!/usr/bin/bash\n"
        "export LD_AUDIT=\"$HOME/.local/share/SLSsteam/SLSsteam.so\"\n"
        "exec /usr/libexec/armada/launch-steam --desktop \"$@\"\n";
    const QByteArray audit = (data + "/SLSsteam/SLSsteam.so").toUtf8();
    const QByteArray entryText =
        "[Desktop Entry]\n"
        "Type=Application\n"
        "Name=Steam\n"
        "Exec=env LD_AUDIT=" + audit + " /usr/libexec/armada/launch-steam --desktop %U\n"
        "Icon=steam\n"
        "MimeType=x-scheme-handler/steam;\n";
    CHECK(writeFile(session, sessionText));
    CHECK(writeFile(wrapper, wrapperText));
    CHECK(QFile::setPermissions(wrapper, QFile::permissions(wrapper) | QFileDevice::ExeOwner));
    CHECK(writeFile(entry, entryText));
    CHECK(SteamLauncher::sessionFiles(home, config, data) == (QStringList{session, wrapper, entry}));

    // Headcrab's steam.sh wrapper, unused on ArmadaOS but present.
    const QString steamSh = data + "/Steam/steam.sh";
    const QByteArray steamShText =
        "#!/usr/bin/env bash\n"
        "    STEAM_CLIENT=\"$HOME/.steam/steam/client.sh\"\n"
        "    INJECT_SLS=\"LD_AUDIT=$HOME/.local/share/SLSsteam/SLSsteam.so\"\n"
        "GameLauncher(){\n"
        "    echo \"Loaded SLSsteam\" & export $INJECT_SLS &> /dev/null\n"
        "    source $STEAM_CLIENT \"$@\" &> /dev/null\n"
        "}\n"
        "GameLauncher \"$@\"\n";
    CHECK(writeFile(steamSh, steamShText));

    Deployer deployer;
    CHECK(deployer.headcrabInstalled());
    CHECK(deployer.deploy());
    CHECK(deployer.launcherConfigured());
    const QString installed = crDataDir() + "/cloud_redirect.so";
    CHECK(readFile(installed) == library);

    // Game mode session: our block follows the LD_AUDIT export and is sourced by bash.
    const QByteArray sessionDone = readFile(session);
    CHECK(sessionDone.startsWith(sessionText + "# BEGIN CloudRedirect preload\n"));
    QProcess bash;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("LD_PRELOAD", "other.so");
    env.insert("HOME", home);
    bash.setProcessEnvironment(env);
    bash.start("/bin/bash", {"-c", "source \"$1\"; printf '%s\\n' \"$LD_PRELOAD\" \"$LD_AUDIT\"", "bash", session});
    CHECK(bash.waitForFinished(5000) && bash.exitCode() == 0);
    CHECK(bash.readAllStandardOutput() == installed.toUtf8() + ":other.so\n" + audit + "\n");

    // Desktop wrapper: same block, before the exec line; mode kept.
    const QByteArray wrapperDone = readFile(wrapper);
    CHECK(wrapperDone.startsWith("#!/usr/bin/bash\nexport LD_AUDIT=\"$HOME/.local/share/SLSsteam/SLSsteam.so\"\n"
                                 "# BEGIN CloudRedirect preload\n"));
    CHECK(wrapperDone.endsWith("# END CloudRedirect preload\nexec /usr/libexec/armada/launch-steam --desktop \"$@\"\n"));
    CHECK(QFileInfo(wrapper).isExecutable());

    // Menu entry: LD_PRELOAD right after LD_AUDIT in the env assignments.
    QByteArray entryDone = entryText;
    entryDone.replace("SLSsteam.so /usr", "SLSsteam.so LD_PRELOAD=" + installed.toUtf8() + " /usr");
    CHECK(readFile(entry) == entryDone);

    // steam.sh is configured as well.
    CHECK(readFile(steamSh).count("# BEGIN CloudRedirect preload") == 1);

    // Nothing changes on update, and a check reports it configured.
    CHECK(deployer.update());
    CHECK(readFile(session) == sessionDone && readFile(wrapper) == wrapperDone && readFile(entry) == entryDone);
    deployer.checkPrerequisites();
    CHECK(deployer.launcherConfigured() && !deployer.launcherRepairAvailable());

    // A Headcrab rerun rewrites the files: repair is offered and restores them.
    CHECK(writeFile(session, sessionText));
    CHECK(writeFile(entry, entryText));
    deployer.checkPrerequisites();
    CHECK(!deployer.launcherConfigured() && deployer.launcherRepairAvailable());
    CHECK(deployer.repairLauncher());
    CHECK(readFile(session) == sessionDone && readFile(entry) == entryDone && readFile(wrapper) == wrapperDone);

    // Removal restores every file byte for byte.
    CHECK(deployer.undeploy());
    CHECK(readFile(session) == sessionText && readFile(wrapper) == wrapperText && readFile(entry) == entryText);
    CHECK(readFile(steamSh) == steamShText);
    CHECK(!QFile::exists(installed));

    // Valve's own steam.sh is not used here, so it does not block the setup.
    const QByteArray valveSh = "#!/usr/bin/env bash\nexport LD_PRELOAD=\nexec steam\n";
    CHECK(writeFile(steamSh, valveSh));
    deployer.checkPrerequisites();
    CHECK(deployer.deploy());
    CHECK(deployer.launcherConfigured());
    CHECK(readFile(session) == sessionDone && readFile(entry) == entryDone && readFile(steamSh) == valveSh);
    CHECK(deployer.undeploy());
    CHECK(readFile(session) == sessionText && readFile(steamSh) == valveSh);
    CHECK(writeFile(steamSh, steamShText));

    // Lines added by hand earlier count as configured and are left alone.
    const QByteArray handSession = sessionText + "export LD_PRELOAD=\"$HOME/.local/share/CloudRedirect/cloud_redirect.so\"\n";
    CHECK(writeFile(session, handSession));
    CHECK(SteamLauncher::inspect(session, installed) == SteamLauncher::State::Configured);
    CHECK(SteamLauncher::remove(session, installed) && readFile(session) == handSession);
    CHECK(SteamLauncher::inspect(entry, installed) == SteamLauncher::State::NeedsRepair);
    CHECK(writeFile(entry, entryDone));
    CHECK(SteamLauncher::inspect(entry, installed) == SteamLauncher::State::Configured);

    // Someone else's LD_PRELOAD: no file is touched, not even the supported ones.
    CHECK(writeFile(session, sessionText));
    QByteArray otherEntry = entryText;
    otherEntry.replace("SLSsteam.so /usr", "SLSsteam.so LD_PRELOAD=/opt/other.so /usr");
    CHECK(writeFile(entry, otherEntry));
    const QStringList files{session, wrapper, entry};
    CHECK(SteamLauncher::inspect(files, installed) == SteamLauncher::State::Unsupported);
    CHECK(!SteamLauncher::repair(files, installed));
    CHECK(readFile(session) == sessionText && readFile(entry) == otherEntry && readFile(wrapper) == wrapperText);

    // An edited block is neither rewritten nor removed.
    CHECK(writeFile(entry, entryText));
    CHECK(SteamLauncher::repair(files, installed));
    QByteArray edited = readFile(session);
    edited.replace("unset _cloudredirect_so", "unset _something_else");
    CHECK(writeFile(session, edited));
    CHECK(SteamLauncher::inspect(session, installed) == SteamLauncher::State::Unsupported);
    CHECK(!SteamLauncher::remove(session, installed) && readFile(session) == edited);

    // A symlinked start file is never followed.
    CHECK(QFile::remove(wrapper) && QFile::link(entry, wrapper));
    CHECK(SteamLauncher::inspect(wrapper, installed) == SteamLauncher::State::Unsupported);

    std::printf("deployer_session_tests: OK\n");
    return 0;
}

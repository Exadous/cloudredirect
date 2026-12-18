import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import "pages"

ApplicationWindow {
    id: root
    width: 720
    height: 620
    minimumWidth: 600
    minimumHeight: 500
    title: "CloudRedirect"
    visible: true

    // Navigate to Setup tab after deploy/undeploy actions if needed
    Connections {
        target: deployer
        function onCheckCompleted() {
            if (deployer && (!deployer.alreadyDeployed || deployer.updateAvailable)) {
                tabBar.currentIndex = 4  // Setup tab
            }
        }
    }

    // Auto-update prompt on first launch + initial setup navigation
    Component.onCompleted: {
        if (deployer && (!deployer.alreadyDeployed || deployer.updateAvailable)) {
            tabBar.currentIndex = 4
        }
        if (backend && backend.shouldOfferAutoUpdates()) {
            autoUpdateDialog.open()
        } else if (backend) {
            backend.checkForFlatpakUpdate()
        }
    }

    Connections {
        target: backend
        function onFlatpakUpdateAvailable() {
            updateAvailableDialog.open()
        }
        function onFlatpakUpdateCompleted(success) {
            if (success) {
                restartDialog.open()
            }
        }
    }

    Dialog {
        id: updateAvailableDialog
        title: "Update Available"
        modal: true
        standardButtons: Dialog.NoButton
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 440)

        ColumnLayout {
            anchors.fill: parent
            spacing: 10

            Label {
                text: "A new version of CloudRedirect is available."
                font.bold: true
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            Label {
                text: "Update now to get the latest features and fixes."
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                opacity: 0.7
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4

                Item { Layout.fillWidth: true }

                Button {
                    text: "Later"
                    onClicked: updateAvailableDialog.close()
                }

                Button {
                    text: "Update Now"
                    highlighted: true
                    onClicked: {
                        if (backend) backend.applyFlatpakUpdate()
                        updateAvailableDialog.close()
                    }
                }
            }
        }
    }

    Dialog {
        id: restartDialog
        title: "Update Installed"
        modal: true
        standardButtons: Dialog.Ok
        onAccepted: if (backend) backend.restartApp()
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 440)

        ColumnLayout {
            anchors.fill: parent

            Label {
                text: "CloudRedirect has been updated. Click OK to restart it with the new version."
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }
        }
    }

    Dialog {
        id: autoUpdateDialog
        title: "Enable Automatic Updates"
        modal: true
        standardButtons: Dialog.NoButton
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 440)

        ColumnLayout {
            anchors.fill: parent
            spacing: 10

            Label {
                text: "Would you like to receive automatic updates?"
                font.bold: true
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            Label {
                text: "This copy of CloudRedirect has no update source. It can reinstall itself once from the CloudRedirect GitHub repository; after that, new versions arrive through Flatpak updates."
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                opacity: 0.7
            }

            RowLayout {
                Layout.fillWidth: true
                Layout.topMargin: 4

                Item { Layout.fillWidth: true }

                Button {
                    text: "Not Now"
                    onClicked: {
                        if (backend) backend.dismissAutoUpdatePrompt()
                        autoUpdateDialog.close()
                    }
                }

                Button {
                    text: "Enable Updates"
                    highlighted: true
                    onClicked: {
                        if (backend) backend.enableAutoUpdates()
                        autoUpdateDialog.close()
                    }
                }
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TabBar {
            id: tabBar
            Layout.fillWidth: true

            // Size each tab to its label so wider labels aren't truncated.
            // org.kde.desktop paints without a contentItem, so never read it here.
            TabButton { text: "Dashboard";      width: implicitWidth }
            TabButton { text: "Apps";           width: implicitWidth }
            TabButton { text: "Backups";        width: implicitWidth }
            TabButton { text: "Cloud Provider"; width: implicitWidth }
            TabButton { text: "Setup";          width: implicitWidth }
            TabButton { text: "Stats Sync";     width: implicitWidth }
            TabButton { text: "Migration";      width: implicitWidth }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabBar.currentIndex

            DashboardPage {}
            AppsPage {}
            BackupsPage {}
            CloudProviderPage {}
            SetupPage {}
            StatsPage {}
            MigrationPage {}
        }
    }
}

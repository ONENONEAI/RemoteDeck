import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import RemoteDeck.UI

// RemoteDeck · 极简黑金（冷静 · 克制 · 干净 · 直接）
ApplicationWindow {
    id: root
    width: 1080
    height: 700
    minimumWidth: 860
    minimumHeight: 540
    visible: true
    title: "RemoteDeck"
    color: colBg

    // ==================== 极简黑金色阶 ====================
    readonly property color colBg:          "#0A0A0C"  // 主画布
    readonly property color colSidebar:     "#0E0E11"  // 侧栏
    readonly property color colCard:        "#131317"  // 卡片/行
    readonly property color colCardHover:   "#18181D"  // 悬停
    readonly property color colLine:        "#1E1E24"  // 极细分割线
    readonly property color colGold:        "#C8A86B"  // 哑光浅金
    readonly property color colGoldHi:      "#DFC48E"  // 高光金
    readonly property color colGoldLine:    "#3E3423"  // 暗金细边
    readonly property color colGoldTint:    "#181510"  // 极淡金底
    readonly property color colText:        "#F2F0EC"  // 主字
    readonly property color colMuted:       "#7E7B76"  // 次字
    readonly property color colFaint:       "#4D4B48"  // 弱字
    readonly property color colDanger:      "#B5544E"  // 克制暗红

    property string currentPage: "all"       // "all" | "detail" | "assist" | "fav" | "settings"
    property string selectedDeviceName: "C28"
    property string selectedHostIp: "127.0.0.1"
    property int selectedHostPort: 48900
    property bool myExpanded: true
    property bool assistExpanded: true
    property bool showGuide: true
    property bool detailMoreOpen: false
    property string detailSub: ""            // "" | "files" | "term"
    property bool currentFav: true
    property bool opsDrawerOpen: false
    property bool keyboardOpen: false
    property string kbTab: "ime"             // "ime" | "shortcut" | "pc"
    property bool mousePadOpen: false
    property bool leftDragLocked: false
    property bool modCtrl: false
    property bool modShift: false
    property bool modAlt: false
    property bool modWin: false
    property bool showPrivacyNotice: true
    property bool privacyEnabled: false
    property bool soundEnabled: true
    property bool watchOnly: false
    property string toastText: ""

    Timer { id: toastTimer; interval: 2400; onTriggered: root.toastText = "" }
    function showToast(msg) { root.toastText = msg; toastTimer.restart() }

    function ensureControlAllowed() {
        if (root.watchOnly) {
            root.showToast("当前为「仅观看」模式，请点右上角或「操作」关闭仅观看")
            return false
        }
        return true
    }

    function sendVirtualKey(hid) {
        if (!ensureControlAllowed()) return
        var combo = []
        if (root.modCtrl)  combo.push(0xE0)
        if (root.modShift) combo.push(0xE1)
        if (root.modAlt)   combo.push(0xE2)
        if (root.modWin)   combo.push(0xE3)
        combo.push(hid)
        if (combo.length > 1) {
            controllerVM.sendKeyCombo(combo)
            root.modCtrl = false; root.modShift = false; root.modAlt = false; root.modWin = false
        } else {
            controllerVM.sendKeyTap(hid)
        }
    }

    // ==================== 极简定制控件 ====================
    component CleanBtn : Button {
        id: b
        property bool primary: false
        property bool activeState: false
        property bool danger: false
        implicitHeight: 34
        leftPadding: 14; rightPadding: 14
        hoverEnabled: true
        background: Rectangle {
            radius: 8
            color: {
                if (b.primary) return b.down ? "#B49356" : (b.hovered ? root.colGoldHi : root.colGold)
                if (b.activeState) return root.colGoldTint
                return b.hovered ? root.colCardHover : root.colCard
            }
            border.width: b.primary ? 0 : 1
            border.color: {
                if (b.danger) return b.hovered ? root.colDanger : "#3D2120"
                if (b.activeState) return root.colGold
                return b.hovered ? root.colGoldLine : root.colLine
            }
            Behavior on color { ColorAnimation { duration: 120 } }
            Behavior on border.color { ColorAnimation { duration: 120 } }
        }
        contentItem: Label {
            text: b.text
            font.pixelSize: 12
            font.weight: b.primary ? Font.DemiBold : Font.Normal
            color: {
                if (b.primary) return "#0A0908"
                if (b.danger) return root.colDanger
                if (b.activeState) return root.colGoldHi
                return b.hovered ? root.colText : "#C8C5BF"
            }
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
    }

    component NavRow : Button {
        id: n
        property bool active: false
        Layout.fillWidth: true
        Layout.preferredHeight: 38
        hoverEnabled: true
        background: Rectangle {
            radius: 8
            color: n.active ? "#171614" : (n.hovered ? "#131317" : "transparent")
            Rectangle {
                visible: n.active
                width: 2.5; height: 16; radius: 2; color: root.colGold
                anchors.left: parent.left; anchors.verticalCenter: parent.verticalCenter
            }
        }
        contentItem: Label {
            text: n.text
            leftPadding: 22
            font.pixelSize: 13
            font.weight: n.active ? Font.Medium : Font.Normal
            color: n.active ? root.colGoldHi : (n.hovered ? root.colText : root.colMuted)
            verticalAlignment: Text.AlignVCenter
        }
    }

    component CleanField : TextField {
        id: f
        implicitHeight: 38
        leftPadding: 12; rightPadding: 12
        color: root.colText
        placeholderTextColor: root.colFaint
        selectionColor: "#3E3423"
        selectedTextColor: root.colGoldHi
        font.pixelSize: 13
        background: Rectangle {
            radius: 8
            color: root.colBg
            border.width: 1
            border.color: f.activeFocus ? root.colGold : root.colLine
        }
    }

    component CleanSwitch : CheckBox {
        id: sw
        hoverEnabled: true
        indicator: Rectangle {
            implicitWidth: 34; implicitHeight: 20; radius: 10
            x: sw.width - width - sw.rightPadding
            y: (sw.height - height) / 2
            color: sw.checked ? root.colGold : "#24242A"
            Behavior on color { ColorAnimation { duration: 140 } }
            Rectangle {
                width: 14; height: 14; radius: 7
                x: sw.checked ? parent.width - width - 3 : 3
                anchors.verticalCenter: parent.verticalCenter
                color: sw.checked ? "#0A0908" : "#8E8B85"
                Behavior on x { NumberAnimation { duration: 140; easing.type: Easing.OutCubic } }
            }
        }
        contentItem: Label {
            text: sw.text
            color: root.colText
            font.pixelSize: 13
            rightPadding: 44
            verticalAlignment: Text.AlignVCenter
        }
    }

    // ==================== 主大厅 ====================
    RowLayout {
        anchors.fill: parent
        spacing: 0
        visible: !controllerVM.connected

        // 左侧导航栏（完全贴合 UU 极简结构：我的设备 / 远程协助 / 设置）
        Rectangle {
            Layout.preferredWidth: 216
            Layout.fillHeight: true
            color: root.colSidebar

            Rectangle {
                anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
                width: 1; color: root.colLine
            }

            ColumnLayout {
                anchors.fill: parent
                anchors.margins: 14
                spacing: 4

                // 品牌标（克制干脆，无副标）
                RowLayout {
                    spacing: 10
                    Layout.leftMargin: 6
                    Layout.topMargin: 4
                    Layout.bottomMargin: 20
                    Rectangle {
                        width: 24; height: 24; radius: 6
                        color: "transparent"
                        border.width: 1.2; border.color: root.colGold
                        Rectangle {
                            width: 6; height: 6; radius: 3; color: root.colGold
                            anchors.centerIn: parent
                        }
                    }
                    Label {
                        text: "RemoteDeck"
                        color: root.colText
                        font.pixelSize: 14
                        font.weight: Font.DemiBold
                        font.letterSpacing: 0.4
                    }
                }

                // 我的设备
                MouseArea {
                    Layout.fillWidth: true; Layout.preferredHeight: 30
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.myExpanded = !root.myExpanded
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
                        Label { text: "我的设备"; color: root.colMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Label { text: root.myExpanded ? "⌃" : "⌄"; color: root.colFaint; font.pixelSize: 11 }
                    }
                }
                NavRow {
                    visible: root.myExpanded
                    text: "全部设备"
                    active: root.currentPage === "all" || root.currentPage === "detail"
                    onClicked: root.currentPage = "all"
                }

                // 远程协助
                MouseArea {
                    Layout.fillWidth: true; Layout.preferredHeight: 30; Layout.topMargin: 12
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.assistExpanded = !root.assistExpanded
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 8; anchors.rightMargin: 8
                        Label { text: "远程协助"; color: root.colMuted; font.pixelSize: 12 }
                        Item { Layout.fillWidth: true }
                        Label { text: root.assistExpanded ? "⌃" : "⌄"; color: root.colFaint; font.pixelSize: 11 }
                    }
                }
                NavRow {
                    visible: root.assistExpanded
                    text: "开始协助"
                    active: root.currentPage === "assist"
                    onClicked: root.currentPage = "assist"
                }
                NavRow {
                    visible: root.assistExpanded
                    text: "收藏设备"
                    active: root.currentPage === "fav"
                    onClicked: root.currentPage = "fav"
                }

                Item { Layout.fillHeight: true }

                Rectangle { Layout.fillWidth: true; height: 1; color: root.colLine; Layout.bottomMargin: 6 }
                NavRow {
                    text: "设置"
                    active: root.currentPage === "settings"
                    onClicked: root.currentPage = "settings"
                }
            }
        }

        // 右侧纯净主区（零背景废话，纯留白）
        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: root.colBg

            // ---------- 页 1：全部设备 ----------
            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 36; anchors.rightMargin: 36; anchors.topMargin: 32; anchors.bottomMargin: 28
                spacing: 16
                visible: root.currentPage === "all"

                RowLayout {
                    Layout.fillWidth: true; Layout.maximumWidth: 720
                    Label { text: "全部设备"; color: root.colText; font.pixelSize: 22; font.weight: Font.DemiBold }
                    Item { Layout.fillWidth: true }
                    CleanBtn { text: "刷新"; onClicked: controllerVM.refreshLanDevices() }
                }

                // 极简可关闭提示卡（贴合 UU 布局）
                Rectangle {
                    visible: root.showGuide
                    Layout.fillWidth: true; Layout.maximumWidth: 720
                    implicitHeight: 74; radius: 10
                    color: root.colCard; border.width: 1; border.color: root.colLine
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 18; anchors.rightMargin: 14; spacing: 12
                        ColumnLayout {
                            Layout.fillWidth: true; spacing: 4
                            Label { text: "添加你的其他设备"; color: root.colText; font.pixelSize: 13; font.weight: Font.Medium }
                            Label { text: "在其他设备登录同一账号后，即可进行远程办公、远程游戏以及文件传输。"; color: root.colMuted; font.pixelSize: 12 }
                        }
                        MouseArea {
                            implicitWidth: 24; implicitHeight: 24; cursorShape: Qt.PointingHandCursor
                            onClicked: root.showGuide = false
                            Label { anchors.centerIn: parent; text: "×"; color: root.colMuted; font.pixelSize: 15 }
                        }
                    }
                }

                Label {
                    text: "⌄  电脑 " + controllerVM.deviceList.length
                    color: root.colMuted; font.pixelSize: 12
                    Layout.topMargin: 4
                }

                // 单行清爽设备卡（不堆垃圾参数）
                ListView {
                    Layout.fillWidth: true; Layout.maximumWidth: 720; Layout.fillHeight: true
                    spacing: 10; model: controllerVM.deviceList; clip: true
                    delegate: Rectangle {
                        width: ListView.view.width; height: 60; radius: 10
                        color: rowHover.containsMouse ? root.colCardHover : root.colCard
                        border.width: 1
                        border.color: rowHover.containsMouse ? root.colGoldLine : root.colLine
                        Behavior on color { ColorAnimation { duration: 120 } }
                        Behavior on border.color { ColorAnimation { duration: 120 } }

                        RowLayout {
                            anchors.fill: parent; anchors.leftMargin: 16; anchors.rightMargin: 18; spacing: 12

                            Rectangle {
                                width: 32; height: 32; radius: 7
                                color: root.colGoldTint; border.width: 1; border.color: root.colGoldLine
                                Label { anchors.centerIn: parent; text: "⊞"; color: root.colGold; font.pixelSize: 14 }
                            }

                            Label {
                                text: modelData.alias || "未命名设备"
                                color: root.colText; font.pixelSize: 14; font.weight: Font.Medium
                            }

                            Rectangle {
                                visible: controllerVM.isLocalMachineIp(modelData.hostIp || "")
                                radius: 4; color: root.colGoldTint
                                implicitWidth: tagLbl.implicitWidth + 10; implicitHeight: 19
                                Label { id: tagLbl; anchors.centerIn: parent; text: "本机"; color: root.colGold; font.pixelSize: 11 }
                            }

                            Item { Layout.fillWidth: true }

                            Rectangle {
                                width: 6; height: 6; radius: 3
                                color: modelData.online ? root.colGold : root.colFaint
                            }
                            Label { text: "›"; color: rowHover.containsMouse ? root.colGold : root.colFaint; font.pixelSize: 16 }
                        }

                        MouseArea {
                            id: rowHover; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                root.selectedDeviceName = modelData.alias || "C28"
                                root.selectedHostIp = modelData.hostIp || "127.0.0.1"
                                root.selectedHostPort = modelData.port || 48900
                                root.detailMoreOpen = false
                                root.detailSub = ""
                                root.currentPage = "detail"
                            }
                        }
                    }
                }
            }

            // ---------- 页 2：单设备中转页（严格对齐 UU 极简直接感） ----------
            ColumnLayout {
                anchors.fill: parent
                anchors.leftMargin: 36; anchors.rightMargin: 36; anchors.topMargin: 28; anchors.bottomMargin: 28
                spacing: 20
                visible: root.currentPage === "detail"

                // 顶栏：<  ● 在线  C28  ⋮（干净 4 元素）
                RowLayout {
                    Layout.fillWidth: true; Layout.maximumWidth: 560; spacing: 12
                    MouseArea {
                        implicitWidth: 28; implicitHeight: 28; cursorShape: Qt.PointingHandCursor
                        onClicked: root.currentPage = "all"
                        Label { anchors.centerIn: parent; text: "‹"; color: root.colText; font.pixelSize: 22 }
                    }
                    Rectangle {
                        radius: 12; color: "#151412"; border.width: 1; border.color: root.colGoldLine
                        implicitWidth: onRow.implicitWidth + 16; implicitHeight: 24
                        RowLayout {
                            id: onRow; anchors.centerIn: parent; spacing: 6
                            Rectangle { width: 6; height: 6; radius: 3; color: root.colGold }
                            Label { text: "在线"; color: root.colGoldHi; font.pixelSize: 11 }
                        }
                    }
                    Label { text: root.selectedDeviceName; color: root.colText; font.pixelSize: 18; font.weight: Font.DemiBold }
                    Item { Layout.fillWidth: true }
                    MouseArea {
                        implicitWidth: 28; implicitHeight: 28; cursorShape: Qt.PointingHandCursor
                        onClicked: root.detailMoreOpen = !root.detailMoreOpen
                        Label { anchors.centerIn: parent; text: "⋮"; color: root.colMuted; font.pixelSize: 18 }
                    }
                }

                // 展开电源条
                RowLayout {
                    visible: root.detailMoreOpen
                    Layout.fillWidth: true; Layout.maximumWidth: 560; spacing: 8
                    CleanBtn { text: root.currentFav ? "★ 已收藏" : "☆ 收藏"; activeState: root.currentFav; onClicked: root.currentFav = !root.currentFav }
                    CleanBtn { text: "锁屏"; onClicked: { controllerVM.sendPowerAction(0); root.showToast("已锁屏") } }
                    CleanBtn { text: "重启"; onClicked: { controllerVM.sendPowerAction(1); root.showToast("已下发重启") } }
                    CleanBtn { text: "关机"; danger: true; onClicked: { controllerVM.sendPowerAction(2); root.showToast("已下发关机") } }
                }

                // 核心合体大卡：写意黑金流丝视窗（仅底部居中「进入桌面 ›」）+ 底部 4 宫格
                Rectangle {
                    Layout.fillWidth: true; Layout.maximumWidth: 560
                    implicitHeight: 286; radius: 16
                    color: root.colCard
                    border.width: 1; border.color: heroHover.containsMouse ? root.colGoldLine : root.colLine
                    clip: true
                    Behavior on border.color { ColorAnimation { duration: 150 } }

                    ColumnLayout {
                        anchors.fill: parent; spacing: 0

                        Item {
                            Layout.fillWidth: true; Layout.preferredHeight: 214

                            // 写意黑金丝绸光韵（零杂文字，纯粹意境）
                            Canvas {
                                anchors.fill: parent
                                property real hover: heroHover.containsMouse ? 1.0 : 0.0
                                Behavior on hover { NumberAnimation { duration: 240 } }
                                onHoverChanged: requestPaint()
                                onWidthChanged: requestPaint()
                                onHeightChanged: requestPaint()
                                onPaint: {
                                    if (width <= 0 || height <= 0) return
                                    var ctx = getContext("2d")
                                    ctx.clearRect(0, 0, width, height)

                                    // 哑光深漆底
                                    var bg = ctx.createLinearGradient(0, 0, width, height)
                                    bg.addColorStop(0.0, "#121114")
                                    bg.addColorStop(0.55, "#0B0B0E")
                                    bg.addColorStop(1.0, "#08080A")
                                    ctx.fillStyle = bg
                                    ctx.fillRect(0, 0, width, height)

                                    // 柔和中心暖金晕染
                                    var halo = ctx.createRadialGradient(width * 0.52, height * 0.44, 6, width * 0.52, height * 0.44, width * 0.46)
                                    halo.addColorStop(0.0, "rgba(200, 168, 107, " + (0.18 + hover * 0.08) + ")")
                                    halo.addColorStop(0.45, "rgba(200, 168, 107, " + (0.05 + hover * 0.03) + ")")
                                    halo.addColorStop(1.0, "rgba(8, 8, 10, 0)")
                                    ctx.fillStyle = halo
                                    ctx.fillRect(0, 0, width, height)

                                    // 写意流金丝绸弧面（三层半透明墨绸）
                                    ctx.beginPath()
                                    ctx.moveTo(-20, height * 0.78)
                                    ctx.bezierCurveTo(width * 0.25, height * 0.16, width * 0.62, height * 0.92, width + 20, height * 0.22)
                                    ctx.lineTo(width + 20, height)
                                    ctx.lineTo(-20, height)
                                    ctx.closePath()
                                    var silk1 = ctx.createLinearGradient(0, height * 0.2, width, height * 0.85)
                                    silk1.addColorStop(0.0, "rgba(28, 25, 22, 0.55)")
                                    silk1.addColorStop(0.5, "rgba(200, 168, 107, 0.14)")
                                    silk1.addColorStop(1.0, "rgba(12, 12, 15, 0.85)")
                                    ctx.fillStyle = silk1
                                    ctx.fill()

                                    // 一笔克制流金高光丝线
                                    var goldArc = ctx.createLinearGradient(width * 0.12, 0, width * 0.88, 0)
                                    goldArc.addColorStop(0.0, "rgba(200, 168, 107, 0)")
                                    goldArc.addColorStop(0.35, "rgba(223, 196, 142, " + (0.55 + hover * 0.25) + ")")
                                    goldArc.addColorStop(0.70, "rgba(200, 168, 107, " + (0.35 + hover * 0.20) + ")")
                                    goldArc.addColorStop(1.0, "rgba(200, 168, 107, 0)")
                                    ctx.beginPath()
                                    ctx.moveTo(width * 0.04, height * 0.72)
                                    ctx.bezierCurveTo(width * 0.28, height * 0.18, width * 0.60, height * 0.86, width * 0.96, height * 0.24)
                                    ctx.strokeStyle = goldArc
                                    ctx.lineWidth = 1.4
                                    ctx.stroke()

                                    // 底部柔和压暗，承托「进入桌面 ›」
                                    var foot = ctx.createLinearGradient(0, height * 0.58, 0, height)
                                    foot.addColorStop(0.0, "rgba(8, 8, 10, 0)")
                                    foot.addColorStop(1.0, "rgba(8, 8, 10, 0.86)")
                                    ctx.fillStyle = foot
                                    ctx.fillRect(0, height * 0.58, width, height * 0.42)
                                }
                            }

                            // 纯粹克制的底部居中入口（贴合 UU 截图 7）
                            Label {
                                anchors.horizontalCenter: parent.horizontalCenter
                                anchors.bottom: parent.bottom
                                anchors.bottomMargin: 22
                                text: "进入桌面  ›"
                                color: heroHover.containsMouse ? root.colGoldHi : root.colText
                                font.pixelSize: 16
                                font.weight: Font.Medium
                                font.letterSpacing: 1.0
                                Behavior on color { ColorAnimation { duration: 150 } }
                            }

                            MouseArea {
                                id: heroHover; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                onClicked: {
                                    var isLocal = controllerVM.isLocalMachineIp(root.selectedHostIp)
                                    root.watchOnly = isLocal
                                    root.opsDrawerOpen = false
                                    root.keyboardOpen = false
                                    root.mousePadOpen = false
                                    controllerVM.connectLan(root.selectedHostIp, root.selectedHostPort)
                                    if (isLocal) {
                                        root.showToast("连本机默认「仅观看」防抢鼠，点右上角可切换操控")
                                    }
                                }
                            }
                        }

                        // 底部 4 项直达（干净无杂线）
                        RowLayout {
                            Layout.fillWidth: true; Layout.fillHeight: true; spacing: 0
                            Repeater {
                                model: [
                                    { key: "files", label: "文件传输", icon: "▤" },
                                    { key: "watch", label: "观看模式", icon: "▷" },
                                    { key: "term",  label: "终端",     icon: ">_" },
                                    { key: "more",  label: "更多",     icon: "⊞" }
                                ]
                                delegate: Rectangle {
                                    Layout.fillWidth: true; Layout.fillHeight: true
                                    color: qHover.containsMouse ? root.colCardHover : "transparent"
                                    ColumnLayout {
                                        anchors.centerIn: parent; spacing: 4
                                        Label {
                                            Layout.alignment: Qt.AlignHCenter
                                            text: modelData.icon
                                            color: qHover.containsMouse ? root.colGoldHi : root.colGold
                                            font.pixelSize: 14
                                        }
                                        Label {
                                            Layout.alignment: Qt.AlignHCenter
                                            text: modelData.label
                                            color: qHover.containsMouse ? root.colText : "#C8C5BF"
                                            font.pixelSize: 12
                                        }
                                    }
                                    MouseArea {
                                        id: qHover; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                        onClicked: {
                                            if (modelData.key === "watch") {
                                                root.watchOnly = true
                                                controllerVM.connectLan(root.selectedHostIp, root.selectedHostPort)
                                            } else if (modelData.key === "more") {
                                                root.detailMoreOpen = !root.detailMoreOpen
                                            } else {
                                                root.detailSub = (root.detailSub === modelData.key) ? "" : modelData.key
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // 轻展开（仅点击文件/终端时出现）
                Rectangle {
                    visible: root.detailSub === "files" || root.detailSub === "term"
                    Layout.fillWidth: true; Layout.maximumWidth: 560; implicitHeight: 54; radius: 10
                    color: root.colCard; border.width: 1; border.color: root.colGoldLine
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 16; anchors.rightMargin: 14
                        Label {
                            text: root.detailSub === "files" ? "双向文件传输通道已就绪" : ("ConPTY 终端 · " + root.selectedHostIp)
                            color: root.colText; font.pixelSize: 12
                        }
                        Item { Layout.fillWidth: true }
                        CleanBtn {
                            primary: true
                            text: root.detailSub === "files" ? "选择文件" : "打开终端"
                            onClicked: root.showToast(root.detailSub === "files" ? "已打开文件传输" : "已连接远程终端")
                        }
                    }
                }

                // 快速启动（零废话）
                Label { text: "快速启动"; color: root.colText; font.pixelSize: 16; font.weight: Font.DemiBold }

                Rectangle {
                    Layout.fillWidth: true; Layout.maximumWidth: 560; implicitHeight: 128; radius: 14
                    color: addHov.containsMouse ? root.colCardHover : root.colCard
                    border.width: 1; border.color: addHov.containsMouse ? root.colGoldLine : root.colLine
                    ColumnLayout {
                        anchors.centerIn: parent; spacing: 8
                        Rectangle {
                            Layout.alignment: Qt.AlignHCenter
                            width: 34; height: 34; radius: 17; color: "#1B1A1E"
                            Label { anchors.centerIn: parent; text: "+"; color: root.colGold; font.pixelSize: 18 }
                        }
                        Label { Layout.alignment: Qt.AlignHCenter; text: "添加应用"; color: root.colMuted; font.pixelSize: 12 }
                    }
                    MouseArea {
                        id: addHov; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                        onClicked: root.showToast("连接后可固定常用应用")
                    }
                }

                Item { Layout.fillHeight: true }
            }

            // ---------- 页 3：开始协助 ----------
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 36; spacing: 18
                visible: root.currentPage === "assist"
                Label { text: "开始协助"; color: root.colText; font.pixelSize: 22; font.weight: Font.DemiBold }
                RowLayout {
                    Layout.fillWidth: true; Layout.maximumWidth: 660; spacing: 10
                    CleanField { id: lanHost; Layout.fillWidth: true; text: "127.0.0.1"; placeholderText: "设备码或局域网 IP" }
                    CleanField { id: lanPort; Layout.preferredWidth: 110; text: "48900"; placeholderText: "端口" }
                    CleanBtn {
                        primary: true; implicitHeight: 38; text: "连接"
                        onClicked: {
                            root.watchOnly = controllerVM.isLocalMachineIp(lanHost.text)
                            controllerVM.connectLan(lanHost.text, parseInt(lanPort.text) || 48900)
                        }
                    }
                }
                Item { Layout.fillHeight: true }
            }

            // ---------- 页 4：收藏设备 ----------
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 36; spacing: 16
                visible: root.currentPage === "fav"
                Label { text: "收藏设备"; color: root.colText; font.pixelSize: 22; font.weight: Font.DemiBold }
                Rectangle {
                    visible: root.currentFav
                    Layout.fillWidth: true; Layout.maximumWidth: 720; height: 60; radius: 10
                    color: favHov.containsMouse ? root.colCardHover : root.colCard
                    border.width: 1; border.color: favHov.containsMouse ? root.colGoldLine : root.colLine
                    RowLayout {
                        anchors.fill: parent; anchors.leftMargin: 18; anchors.rightMargin: 18
                        Label { text: "★"; color: root.colGold; font.pixelSize: 13 }
                        Label { text: root.selectedDeviceName; color: root.colText; font.pixelSize: 14; font.weight: Font.Medium }
                        Item { Layout.fillWidth: true }
                        Label { text: "›"; color: root.colMuted; font.pixelSize: 16 }
                    }
                    MouseArea { id: favHov; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor; onClicked: root.currentPage = "detail" }
                }
                Item { Layout.fillHeight: true }
            }

            // ---------- 页 5：设置 ----------
            ColumnLayout {
                anchors.fill: parent; anchors.margins: 36; spacing: 16
                visible: root.currentPage === "settings"
                Label { text: "设置"; color: root.colText; font.pixelSize: 22; font.weight: Font.DemiBold }
                Rectangle {
                    Layout.fillWidth: true; Layout.maximumWidth: 620
                    implicitHeight: 164; radius: 12
                    color: root.colCard; border.width: 1; border.color: root.colLine
                    ColumnLayout {
                        anchors.fill: parent; anchors.leftMargin: 18; anchors.rightMargin: 18; spacing: 0
                        CleanSwitch { Layout.fillWidth: true; Layout.fillHeight: true; checked: true; text: "开机自启（支持锁屏与 UAC 远控）" }
                        Rectangle { Layout.fillWidth: true; height: 1; color: root.colLine }
                        CleanSwitch { Layout.fillWidth: true; Layout.fillHeight: true; checked: true; text: "断开远程连接后自动锁屏" }
                        Rectangle { Layout.fillWidth: true; height: 1; color: root.colLine }
                        CleanSwitch { Layout.fillWidth: true; Layout.fillHeight: true; checked: root.showPrivacyNotice; onToggled: root.showPrivacyNotice = checked; text: "未开启防窥模式时顶部提醒" }
                    }
                }
                Item { Layout.fillHeight: true }
            }
        }
    }

    // ==================== 沉浸控屏（贴合 UU 极简 4 键栏 + 真实鼠标板 + 真实三段键盘） ====================
    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        visible: controllerVM.connected

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            Item {
                Layout.fillWidth: true; Layout.fillHeight: true

                VideoRhiItem {
                    id: videoCanvas
                    anchors.fill: parent
                    focus: controllerVM.connected && !root.keyboardOpen
                    Component.onCompleted: controllerVM.attachVideoSurface(videoCanvas)
                    onKeyHidEvent: function(hidUsage, pressed) {
                        if (!root.watchOnly) controllerVM.sendKeyHid(hidUsage, pressed)
                    }
                    onTextInputEvent: function(text) {
                        if (!root.watchOnly) controllerVM.sendText(text)
                    }

                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton | Qt.BackButton | Qt.ForwardButton

                        function mapQtBtn(b) {
                            if (b === Qt.LeftButton) return 1
                            if (b === Qt.RightButton) return 2
                            if (b === Qt.MiddleButton) return 3
                            if (b === Qt.BackButton) return 4
                            if (b === Qt.ForwardButton) return 5
                            return 0
                        }

                        onPositionChanged: function(mouse) {
                            if (!root.watchOnly && !controllerVM.relativeMouse && width > 0 && height > 0) {
                                var pt = videoCanvas.mapItemToVideoNormalized(mouse.x, mouse.y)
                                controllerVM.sendMouseAbs(pt.x, pt.y)
                            }
                        }
                        onPressed: function(mouse) {
                            videoCanvas.forceActiveFocus()
                            if (root.watchOnly) return
                            if (!controllerVM.relativeMouse && width > 0 && height > 0) {
                                var pt = videoCanvas.mapItemToVideoNormalized(mouse.x, mouse.y)
                                controllerVM.sendMouseAbs(pt.x, pt.y)
                            }
                            var btn = mapQtBtn(mouse.button)
                            if (btn > 0) controllerVM.sendMouseButton(btn, true)
                        }
                        onReleased: function(mouse) {
                            if (root.watchOnly) return
                            var btn = mapQtBtn(mouse.button)
                            if (btn > 0) controllerVM.sendMouseButton(btn, false)
                        }
                        onWheel: function(wheel) {
                            if (!root.watchOnly) controllerVM.sendMouseWheel(wheel.angleDelta.x, wheel.angleDelta.y)
                        }
                    }
                }

                // 右上角极小 FPS + 一键切换「仅观看 / 操控中」状态胶囊
                RowLayout {
                    anchors.top: parent.top; anchors.right: parent.right; anchors.margins: 10
                    spacing: 8
                    Rectangle {
                        radius: 6
                        color: root.watchOnly ? "#D91C1812" : "#B80B0B0D"
                        border.width: 1; border.color: root.watchOnly ? root.colGold : "#26231D"
                        implicitWidth: modeBadgeLbl.implicitWidth + 14; implicitHeight: 22
                        Label {
                            id: modeBadgeLbl; anchors.centerIn: parent
                            text: root.watchOnly ? "仅观看 · 点此开启操控" : "操控中"
                            color: root.watchOnly ? root.colGoldHi : root.colMuted
                            font.pixelSize: 11
                        }
                        MouseArea {
                            anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                root.watchOnly = !root.watchOnly
                                videoCanvas.forceActiveFocus()
                                root.showToast(root.watchOnly ? "已切为仅观看模式" : "已开启键鼠实时操控")
                            }
                        }
                    }
                    Label {
                        text: controllerVM.osdSummary
                        color: "#B8B2A6"; font.pixelSize: 11
                    }
                }

                // 顶部极简防窥胶囊
                Rectangle {
                    visible: root.showPrivacyNotice && !root.privacyEnabled
                    anchors.top: parent.top; anchors.topMargin: 20; anchors.horizontalCenter: parent.horizontalCenter
                    height: 36; width: pRow.implicitWidth + 28; radius: 10
                    color: "#E60B0B0D"; border.width: 1; border.color: "#2B261E"
                    RowLayout {
                        id: pRow; anchors.centerIn: parent; spacing: 12
                        Label { text: "被控端防窥模式未设置"; color: root.colText; font.pixelSize: 12 }
                        MouseArea {
                            implicitWidth: npLbl.implicitWidth; implicitHeight: 20; cursorShape: Qt.PointingHandCursor
                            onClicked: root.showPrivacyNotice = false
                            Label { id: npLbl; anchors.centerIn: parent; text: "不再提示"; color: root.colGoldHi; font.pixelSize: 12; font.weight: Font.Medium }
                        }
                        MouseArea {
                            implicitWidth: 16; implicitHeight: 20; cursorShape: Qt.PointingHandCursor
                            onClicked: root.showPrivacyNotice = false
                            Label { anchors.centerIn: parent; text: "×"; color: root.colMuted; font.pixelSize: 14 }
                        }
                    }
                }

                // 贴边悬浮鼠标快捷圆钮（真实可控虚拟鼠标/滚轮/触控板）
                Rectangle {
                    id: floatMouseBtn
                    anchors.right: parent.right; anchors.rightMargin: 12
                    anchors.verticalCenter: parent.verticalCenter
                    z: 20
                    width: 40; height: 40; radius: 20
                    color: root.mousePadOpen ? root.colGoldTint : "#D9141418"
                    border.width: 1; border.color: root.mousePadOpen ? root.colGold : "#332E27"
                    Label {
                        anchors.centerIn: parent; text: "🖱"
                        color: root.mousePadOpen ? root.colGoldHi : root.colText; font.pixelSize: 16
                    }
                    MouseArea {
                        anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        onClicked: {
                            root.mousePadOpen = !root.mousePadOpen
                            if (root.mousePadOpen) root.opsDrawerOpen = false
                        }
                    }
                }

                // 拟物极简黑金悬浮鼠标（真实鼠标造型：左键 / 中间可滑动滚轮槽 / 右键 / 掌托微调与双击拖拽）
                Rectangle {
                    visible: root.mousePadOpen
                    anchors.right: floatMouseBtn.left; anchors.rightMargin: 12
                    anchors.verticalCenter: floatMouseBtn.verticalCenter
                    z: 25
                    width: 132; height: 152; radius: 28
                    color: "#F20E0E12"; border.width: 1; border.color: root.colGoldLine
                    clip: true

                    ColumnLayout {
                        anchors.fill: parent; spacing: 0

                        // 上半：左键 + 中间可滑动滚轮槽 + 右键
                        RowLayout {
                            Layout.fillWidth: true; Layout.preferredHeight: 82; spacing: 0

                            // 左键区
                            Rectangle {
                                Layout.fillWidth: true; Layout.fillHeight: true
                                color: lMouse.pressed ? root.colGold : (lMouse.containsMouse ? "#1E1C17" : "transparent")
                                Label {
                                    anchors.centerIn: parent; text: "左键"
                                    font.pixelSize: 12; font.weight: Font.Medium
                                    color: lMouse.pressed ? "#0A0908" : root.colText
                                }
                                MouseArea {
                                    id: lMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: { if (root.ensureControlAllowed()) controllerVM.sendMouseClick(1) }
                                }
                            }

                            // 中间机械滚轮槽（支持上下滑动与点按）
                            Rectangle {
                                Layout.preferredWidth: 26; Layout.fillHeight: true
                                color: "#09090C"
                                Rectangle { anchors.left: parent.left; anchors.top: parent.top; anchors.bottom: parent.bottom; width: 1; color: root.colLine }
                                Rectangle { anchors.right: parent.right; anchors.top: parent.top; anchors.bottom: parent.bottom; width: 1; color: root.colLine }

                                ColumnLayout {
                                    anchors.fill: parent; anchors.topMargin: 6; anchors.bottomMargin: 6; spacing: 2
                                    MouseArea {
                                        Layout.fillWidth: true; Layout.preferredHeight: 16; cursorShape: Qt.PointingHandCursor
                                        onClicked: { if (root.ensureControlAllowed()) controllerVM.sendMouseWheel(0, 120) }
                                        Label { anchors.centerIn: parent; text: "▲"; color: root.colGold; font.pixelSize: 9 }
                                    }
                                    Rectangle {
                                        Layout.alignment: Qt.AlignHCenter
                                        width: 10; height: 28; radius: 5
                                        color: "#181612"; border.width: 1; border.color: root.colGoldLine
                                        Column {
                                            anchors.centerIn: parent; spacing: 3
                                            Rectangle { width: 6; height: 1; color: root.colGold }
                                            Rectangle { width: 6; height: 1; color: root.colGold }
                                            Rectangle { width: 6; height: 1; color: root.colGold }
                                        }
                                        MouseArea {
                                            anchors.fill: parent; cursorShape: Qt.SizeVerCursor
                                            property real wy: 0
                                            onPressed: function(m) { wy = m.y }
                                            onPositionChanged: function(m) {
                                                if (!pressed || !root.ensureControlAllowed()) return
                                                var dy = m.y - wy
                                                if (Math.abs(dy) >= 6) {
                                                    controllerVM.sendMouseWheel(0, dy < 0 ? 120 : -120)
                                                    wy = m.y
                                                }
                                            }
                                        }
                                    }
                                    MouseArea {
                                        Layout.fillWidth: true; Layout.preferredHeight: 16; cursorShape: Qt.PointingHandCursor
                                        onClicked: { if (root.ensureControlAllowed()) controllerVM.sendMouseWheel(0, -120) }
                                        Label { anchors.centerIn: parent; text: "▼"; color: root.colGold; font.pixelSize: 9 }
                                    }
                                }
                            }

                            // 右键区
                            Rectangle {
                                Layout.fillWidth: true; Layout.fillHeight: true
                                color: rMouse.pressed ? root.colGold : (rMouse.containsMouse ? "#1E1C17" : "transparent")
                                Label {
                                    anchors.centerIn: parent; text: "右键"
                                    font.pixelSize: 12; font.weight: Font.Medium
                                    color: rMouse.pressed ? "#0A0908" : root.colText
                                }
                                MouseArea {
                                    id: rMouse; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                                    onClicked: { if (root.ensureControlAllowed()) controllerVM.sendMouseClick(2) }
                                }
                            }
                        }

                        Rectangle { Layout.fillWidth: true; height: 1; color: root.colLine }

                        // 下半：掌托区（按住拖动微调远端光标 + 双击 / 拖拽锁）
                        Item {
                            Layout.fillWidth: true; Layout.fillHeight: true
                            MouseArea {
                                anchors.fill: parent; cursorShape: Qt.SizeAllCursor
                                property real lx: 0; property real ly: 0
                                onPressed: function(m) { lx = m.x; ly = m.y }
                                onPositionChanged: function(m) {
                                    if (!pressed || !root.ensureControlAllowed()) return
                                    var dx = Math.round((m.x - lx) * 2.0)
                                    var dy = Math.round((m.y - ly) * 2.0)
                                    lx = m.x; ly = m.y
                                    if (dx !== 0 || dy !== 0) controllerVM.sendMouseRelDirect(dx, dy)
                                }
                            }
                            ColumnLayout {
                                anchors.fill: parent; anchors.margins: 8; spacing: 6
                                RowLayout {
                                    Layout.fillWidth: true; spacing: 5
                                    CleanBtn { Layout.fillWidth: true; implicitHeight: 28; leftPadding: 4; rightPadding: 4; text: "双击"; onClicked: { if (root.ensureControlAllowed()) controllerVM.sendMouseDoubleClick(1) } }
                                    CleanBtn {
                                        Layout.fillWidth: true; implicitHeight: 28; leftPadding: 4; rightPadding: 4
                                        activeState: root.leftDragLocked; text: root.leftDragLocked ? "松开" : "拖拽"
                                        onClicked: {
                                            if (!root.ensureControlAllowed()) return
                                            root.leftDragLocked = !root.leftDragLocked
                                            controllerVM.sendMouseButton(1, root.leftDragLocked)
                                        }
                                    }
                                }
                                Row {
                                    Layout.alignment: Qt.AlignHCenter; spacing: 4
                                    Rectangle { width: 3; height: 3; radius: 2; color: root.colGold; opacity: 0.45 }
                                    Rectangle { width: 3; height: 3; radius: 2; color: root.colGold; opacity: 0.45 }
                                    Rectangle { width: 3; height: 3; radius: 2; color: root.colGold; opacity: 0.45 }
                                }
                            }
                        }
                    }
                }

                // 右滑烟墨「操作」抽屉
                Rectangle {
                    visible: root.opsDrawerOpen
                    anchors.top: parent.top; anchors.bottom: parent.bottom; anchors.right: parent.right
                    z: 30
                    width: 304; color: "#EB121216"; border.width: 1; border.color: root.colLine

                    ColumnLayout {
                        anchors.fill: parent; anchors.margins: 18; spacing: 14

                        Label {
                            text: root.privacyEnabled ? "● 防窥屏已开启" : "● 隐私安全状态需关注"
                            color: root.colGold; font.pixelSize: 12
                        }

                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            CleanBtn {
                                Layout.fillWidth: true; implicitHeight: 50; danger: true; text: "退出远控"
                                onClicked: {
                                    root.opsDrawerOpen = false; root.keyboardOpen = false; root.mousePadOpen = false
                                    if (root.leftDragLocked) { root.leftDragLocked = false; controllerVM.sendMouseButton(1, false) }
                                    controllerVM.disconnectSession()
                                }
                            }
                            CleanBtn { Layout.fillWidth: true; implicitHeight: 50; activeState: root.soundEnabled; text: root.soundEnabled ? "声音" : "静音"; onClicked: root.soundEnabled = !root.soundEnabled }
                            CleanBtn { Layout.fillWidth: true; implicitHeight: 50; activeState: root.watchOnly; text: "仅观看"; onClicked: root.watchOnly = !root.watchOnly }
                        }

                        Label { text: "操作"; color: root.colMuted; font.pixelSize: 12 }
                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            CleanBtn { Layout.fillWidth: true; activeState: !controllerVM.relativeMouse; text: "鼠标指针"; onClicked: controllerVM.relativeMouse = false }
                            CleanBtn {
                                Layout.fillWidth: true; activeState: controllerVM.relativeMouse; text: "3D 视角"
                                onClicked: {
                                    if (root.watchOnly) root.watchOnly = false
                                    controllerVM.relativeMouse = true
                                    root.opsDrawerOpen = false
                                    videoCanvas.forceActiveFocus()
                                    root.showToast("已开启 RawInput 3D 相对视角（Alt+Tab 自动解锁）")
                                }
                            }
                        }

                        Label { text: "屏幕与帧率"; color: root.colMuted; font.pixelSize: 12 }
                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            Repeater {
                                model: controllerVM.remoteDisplays
                                delegate: CleanBtn {
                                    Layout.fillWidth: true
                                    activeState: controllerVM.activeDisplayId === modelData.id
                                    text: modelData.label
                                    onClicked: controllerVM.switchDisplay(modelData.id)
                                }
                            }
                            CleanBtn {
                                activeState: root.privacyEnabled; text: "隐私屏"
                                onClicked: { root.privacyEnabled = !root.privacyEnabled; controllerVM.setPrivacyScreen(root.privacyEnabled, false) }
                            }
                        }
                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            CleanBtn { Layout.fillWidth: true; activeState: controllerVM.targetFps === 60;  text: "60 帧";  onClicked: controllerVM.applyPreset("H265", 60, 12000) }
                            CleanBtn { Layout.fillWidth: true; activeState: controllerVM.targetFps === 120; text: "120 帧"; onClicked: controllerVM.applyPreset("H265", 120, 25000) }
                            CleanBtn { Layout.fillWidth: true; activeState: controllerVM.targetFps === 144; text: "144 帧"; onClicked: controllerVM.applyPreset("H265", 144, 40000) }
                        }

                        CleanBtn { Layout.fillWidth: true; text: "任务管理器 (Ctrl+Shift+Esc)"; onClicked: { if (root.ensureControlAllowed()) controllerVM.sendKeyCombo([0xE0, 0xE1, 0x29]) } }
                        CleanBtn { Layout.fillWidth: true; text: "Ctrl + Alt + Del"; onClicked: controllerVM.triggerCtrlAltDel() }
                        RowLayout {
                            Layout.fillWidth: true; spacing: 8
                            CleanBtn { Layout.fillWidth: true; text: "锁屏"; onClicked: controllerVM.sendPowerAction(0) }
                            CleanBtn { Layout.fillWidth: true; text: "重启"; onClicked: controllerVM.sendPowerAction(1) }
                            CleanBtn { Layout.fillWidth: true; danger: true; text: "关机"; onClicked: controllerVM.sendPowerAction(2) }
                        }
                        Item { Layout.fillHeight: true }
                    }
                }
            }

            // 右侧纯黑 4 键快控栏
            Rectangle {
                Layout.preferredWidth: 70; Layout.fillHeight: true; color: "#050506"
                ColumnLayout {
                    anchors.fill: parent; anchors.topMargin: 28; anchors.bottomMargin: 28; spacing: 18
                    Repeater {
                        model: [
                            { key: "ops",  glyph: "≡", label: "操作" },
                            { key: "kb",   glyph: "⌨", label: "键盘" },
                            { key: "desk", glyph: "▭", label: "显示桌面" },
                            { key: "wins", glyph: "⊞", label: "所有窗口" }
                        ]
                        delegate: MouseArea {
                            Layout.fillWidth: true; Layout.preferredHeight: 54
                            hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                if (modelData.key === "ops") {
                                    root.opsDrawerOpen = !root.opsDrawerOpen
                                    if (root.opsDrawerOpen) { root.keyboardOpen = false; root.mousePadOpen = false }
                                } else if (modelData.key === "kb") {
                                    root.keyboardOpen = !root.keyboardOpen
                                    if (root.keyboardOpen) { root.opsDrawerOpen = false }
                                    else { videoCanvas.forceActiveFocus() }
                                } else if (modelData.key === "desk") {
                                    if (root.ensureControlAllowed()) controllerVM.sendKeyCombo([0xE3, 0x07])
                                } else {
                                    if (root.ensureControlAllowed()) controllerVM.sendKeyCombo([0xE3, 0x2B])
                                }
                            }
                            ColumnLayout {
                                anchors.centerIn: parent; spacing: 4
                                Label {
                                    Layout.alignment: Qt.AlignHCenter
                                    text: modelData.glyph; font.pixelSize: 16
                                    color: ((modelData.key === "ops" && root.opsDrawerOpen) || (modelData.key === "kb" && root.keyboardOpen))
                                           ? root.colGoldHi : (parent.parent.containsMouse ? root.colGold : "#9E9B95")
                                }
                                Label {
                                    Layout.alignment: Qt.AlignHCenter
                                    text: modelData.label; font.pixelSize: 11
                                    color: ((modelData.key === "ops" && root.opsDrawerOpen) || (modelData.key === "kb" && root.keyboardOpen))
                                           ? root.colGoldHi : (parent.parent.containsMouse ? root.colText : "#8A8781")
                                }
                            }
                        }
                    }
                    Item { Layout.fillHeight: true }
                }
            }
        }

        // ==================== 底部真实三段键盘栏（输入法 | 快捷键 | 电脑键盘） ====================
        Rectangle {
            visible: root.keyboardOpen
            Layout.fillWidth: true
            implicitHeight: kbCol.implicitHeight + 16
            color: root.colSidebar
            border.width: 1; border.color: root.colLine

            ColumnLayout {
                id: kbCol
                anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top
                anchors.margins: 8
                spacing: 8

                // 顶部 3 分栏 + 关闭按钮
                RowLayout {
                    Layout.fillWidth: true; spacing: 6
                    Item { Layout.fillWidth: true }
                    CleanBtn { activeState: root.kbTab === "ime";      implicitHeight: 30; text: "输入法";   onClicked: root.kbTab = "ime" }
                    CleanBtn { activeState: root.kbTab === "shortcut"; implicitHeight: 30; text: "快捷键";   onClicked: root.kbTab = "shortcut" }
                    CleanBtn { activeState: root.kbTab === "pc";       implicitHeight: 30; text: "电脑键盘"; onClicked: root.kbTab = "pc" }
                    Item { Layout.fillWidth: true }
                    CleanBtn {
                        implicitWidth: 30; implicitHeight: 30; leftPadding: 0; rightPadding: 0; text: "×"
                        onClicked: { root.keyboardOpen = false; videoCanvas.forceActiveFocus() }
                    }
                }

                // 分栏 1：输入法（支持直接打中文/英文发送 Unicode + 真实 QWERTY 按键）
                ColumnLayout {
                    visible: root.kbTab === "ime"
                    Layout.fillWidth: true; spacing: 6

                    RowLayout {
                        Layout.fillWidth: true; Layout.maximumWidth: 680; Layout.alignment: Qt.AlignHCenter; spacing: 8
                        CleanField {
                            id: imeField
                            Layout.fillWidth: true; implicitHeight: 34
                            placeholderText: "在此输入中文或英文，按回车直接打到远端电脑..."
                            onAccepted: {
                                if (root.ensureControlAllowed() && text.length > 0) {
                                    controllerVM.sendText(text)
                                    text = ""
                                }
                            }
                        }
                        CleanBtn {
                            primary: true; implicitHeight: 34; text: "发送文字"
                            onClicked: {
                                if (root.ensureControlAllowed() && imeField.text.length > 0) {
                                    controllerVM.sendText(imeField.text)
                                    imeField.text = ""
                                }
                            }
                        }
                        CleanBtn { implicitHeight: 34; text: "回车"; onClicked: root.sendVirtualKey(0x28) }
                        CleanBtn { implicitHeight: 34; text: "退格"; onClicked: root.sendVirtualKey(0x2A) }
                    }

                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter; spacing: 5
                        Repeater {
                            model: [
                                {t:"Q",h:0x14},{t:"W",h:0x1A},{t:"E",h:0x08},{t:"R",h:0x15},{t:"T",h:0x17},
                                {t:"Y",h:0x1C},{t:"U",h:0x18},{t:"I",h:0x0C},{t:"O",h:0x12},{t:"P",h:0x13}
                            ]
                            delegate: CleanBtn { implicitWidth: 46; implicitHeight: 34; leftPadding: 0; rightPadding: 0; text: modelData.t; onClicked: root.sendVirtualKey(modelData.h) }
                        }
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter; spacing: 5
                        Repeater {
                            model: [
                                {t:"A",h:0x04},{t:"S",h:0x16},{t:"D",h:0x07},{t:"F",h:0x09},{t:"G",h:0x0A},
                                {t:"H",h:0x0B},{t:"J",h:0x0D},{t:"K",h:0x0E},{t:"L",h:0x0F}
                            ]
                            delegate: CleanBtn { implicitWidth: 46; implicitHeight: 34; leftPadding: 0; rightPadding: 0; text: modelData.t; onClicked: root.sendVirtualKey(modelData.h) }
                        }
                    }
                    RowLayout {
                        Layout.alignment: Qt.AlignHCenter; spacing: 5
                        CleanBtn { implicitWidth: 56; implicitHeight: 34; leftPadding: 0; rightPadding: 0; activeState: root.modShift; text: "⇧"; onClicked: root.modShift = !root.modShift }
                        Repeater {
                            model: [
                                {t:"Z",h:0x1D},{t:"X",h:0x1B},{t:"C",h:0x06},{t:"V",h:0x19},{t:"B",h:0x05},{t:"N",h:0x11},{t:"M",h:0x10}
                            ]
                            delegate: CleanBtn { implicitWidth: 46; implicitHeight: 34; leftPadding: 0; rightPadding: 0; text: modelData.t; onClicked: root.sendVirtualKey(modelData.h) }
                        }
                        CleanBtn { implicitWidth: 72; implicitHeight: 34; leftPadding: 0; rightPadding: 0; text: "空格"; onClicked: root.sendVirtualKey(0x2C) }
                        CleanBtn { implicitWidth: 56; implicitHeight: 34; leftPadding: 0; rightPadding: 0; text: "⌫"; onClicked: root.sendVirtualKey(0x2A) }
                    }
                }

                // 分栏 2：快捷键（真实组合键 HID 序列）
                GridLayout {
                    visible: root.kbTab === "shortcut"
                    Layout.alignment: Qt.AlignHCenter
                    columns: 5; columnSpacing: 8; rowSpacing: 8
                    Repeater {
                        model: [
                            { t: "Ctrl + C",        seq: [0xE0, 0x06] },
                            { t: "Ctrl + V",        seq: [0xE0, 0x19] },
                            { t: "Ctrl + X",        seq: [0xE0, 0x1B] },
                            { t: "Ctrl + Z",        seq: [0xE0, 0x1D] },
                            { t: "Ctrl + A",        seq: [0xE0, 0x04] },
                            { t: "Alt + Tab",       seq: [0xE2, 0x2B] },
                            { t: "Alt + F4",        seq: [0xE2, 0x3D] },
                            { t: "Win + D",         seq: [0xE3, 0x07] },
                            { t: "Win + Tab",       seq: [0xE3, 0x2B] },
                            { t: "Ctrl+Shift+Esc",  seq: [0xE0, 0xE1, 0x29] }
                        ]
                        delegate: CleanBtn {
                            implicitWidth: 126; implicitHeight: 36; text: modelData.t
                            onClicked: { if (root.ensureControlAllowed()) controllerVM.sendKeyCombo(modelData.seq) }
                        }
                    }
                }

                // 分栏 3：完整标准 6 行 ANSI 电脑键盘（真实比例键帽 + 全部 HID 扫描码 + 粘滞修饰键）
                ColumnLayout {
                    visible: root.kbTab === "pc"
                    Layout.fillWidth: true
                    Layout.maximumWidth: 880
                    Layout.alignment: Qt.AlignHCenter
                    spacing: 4

                    // 第 1 行：Esc + F1~F12 + Ins/Del
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        Repeater {
                            model: [
                                {t:"Esc",h:0x29,w:1.2},{t:"F1",h:0x3A,w:1},{t:"F2",h:0x3B,w:1},{t:"F3",h:0x3C,w:1},{t:"F4",h:0x3D,w:1},
                                {t:"F5",h:0x3E,w:1},{t:"F6",h:0x3F,w:1},{t:"F7",h:0x40,w:1},{t:"F8",h:0x41,w:1},{t:"F9",h:0x42,w:1},
                                {t:"F10",h:0x43,w:1},{t:"F11",h:0x44,w:1},{t:"F12",h:0x45,w:1},{t:"Ins",h:0x49,w:1},{t:"Del",h:0x4C,w:1.2}
                            ]
                            delegate: CleanBtn {
                                Layout.fillWidth: true; Layout.preferredWidth: modelData.w * 42; implicitHeight: 28
                                leftPadding: 0; rightPadding: 0; text: modelData.t
                                onClicked: root.sendVirtualKey(modelData.h)
                            }
                        }
                    }
                    // 第 2 行：数字与符号行
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        Repeater {
                            model: [
                                {t:"`",h:0x35,w:1},{t:"1",h:0x1E,w:1},{t:"2",h:0x1F,w:1},{t:"3",h:0x20,w:1},{t:"4",h:0x21,w:1},
                                {t:"5",h:0x22,w:1},{t:"6",h:0x23,w:1},{t:"7",h:0x24,w:1},{t:"8",h:0x25,w:1},{t:"9",h:0x26,w:1},
                                {t:"0",h:0x27,w:1},{t:"-",h:0x2D,w:1},{t:"=",h:0x2E,w:1},{t:"⌫",h:0x2A,w:2.0}
                            ]
                            delegate: CleanBtn {
                                Layout.fillWidth: true; Layout.preferredWidth: modelData.w * 42; implicitHeight: 32
                                leftPadding: 0; rightPadding: 0; text: modelData.t
                                onClicked: root.sendVirtualKey(modelData.h)
                            }
                        }
                    }
                    // 第 3 行：Tab + Q~P + [ ] \
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        Repeater {
                            model: [
                                {t:"Tab",h:0x2B,w:1.5},{t:"Q",h:0x14,w:1},{t:"W",h:0x1A,w:1},{t:"E",h:0x08,w:1},{t:"R",h:0x15,w:1},
                                {t:"T",h:0x17,w:1},{t:"Y",h:0x1C,w:1},{t:"U",h:0x18,w:1},{t:"I",h:0x0C,w:1},{t:"O",h:0x12,w:1},
                                {t:"P",h:0x13,w:1},{t:"[",h:0x2F,w:1},{t:"]",h:0x30,w:1},{t:"\\",h:0x31,w:1.5}
                            ]
                            delegate: CleanBtn {
                                Layout.fillWidth: true; Layout.preferredWidth: modelData.w * 42; implicitHeight: 32
                                leftPadding: 0; rightPadding: 0; text: modelData.t
                                onClicked: root.sendVirtualKey(modelData.h)
                            }
                        }
                    }
                    // 第 4 行：Caps + A~L + ; ' + Enter
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        Repeater {
                            model: [
                                {t:"Caps",h:0x39,w:1.8},{t:"A",h:0x04,w:1},{t:"S",h:0x16,w:1},{t:"D",h:0x07,w:1},{t:"F",h:0x09,w:1},
                                {t:"G",h:0x0A,w:1},{t:"H",h:0x0B,w:1},{t:"J",h:0x0D,w:1},{t:"K",h:0x0E,w:1},{t:"L",h:0x0F,w:1},
                                {t:";",h:0x33,w:1},{t:"'",h:0x34,w:1},{t:"Enter ↵",h:0x28,w:2.2}
                            ]
                            delegate: CleanBtn {
                                Layout.fillWidth: true; Layout.preferredWidth: modelData.w * 42; implicitHeight: 32
                                leftPadding: 0; rightPadding: 0; text: modelData.t
                                onClicked: root.sendVirtualKey(modelData.h)
                            }
                        }
                    }
                    // 第 5 行：Shift + Z~M + , . / + Shift + ↑
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 92; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modShift; text: "Shift"; onClicked: root.modShift = !root.modShift }
                        Repeater {
                            model: [
                                {t:"Z",h:0x1D},{t:"X",h:0x1B},{t:"C",h:0x06},{t:"V",h:0x19},{t:"B",h:0x05},
                                {t:"N",h:0x11},{t:"M",h:0x10},{t:",",h:0x36},{t:".",h:0x37},{t:"/",h:0x38}
                            ]
                            delegate: CleanBtn {
                                Layout.fillWidth: true; Layout.preferredWidth: 42; implicitHeight: 32
                                leftPadding: 0; rightPadding: 0; text: modelData.t
                                onClicked: root.sendVirtualKey(modelData.h)
                            }
                        }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 68; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modShift; text: "Shift"; onClicked: root.modShift = !root.modShift }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 42; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "↑"; onClicked: root.sendVirtualKey(0x52) }
                    }
                    // 第 6 行：Ctrl Win Alt Space Alt Home End ← ↓ →
                    RowLayout {
                        Layout.fillWidth: true; spacing: 4
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 58; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modCtrl; text: "Ctrl"; onClicked: root.modCtrl = !root.modCtrl }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 50; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modWin;  text: "Win";  onClicked: root.modWin  = !root.modWin }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 52; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modAlt;  text: "Alt";  onClicked: root.modAlt  = !root.modAlt }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 236; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: ""; onClicked: root.sendVirtualKey(0x2C) }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 50; implicitHeight: 32; leftPadding: 0; rightPadding: 0; activeState: root.modAlt;  text: "Alt";  onClicked: root.modAlt  = !root.modAlt }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 46; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "Home"; onClicked: root.sendVirtualKey(0x4A) }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 44; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "End";  onClicked: root.sendVirtualKey(0x4D) }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 42; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "←"; onClicked: root.sendVirtualKey(0x50) }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 42; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "↓"; onClicked: root.sendVirtualKey(0x51) }
                        CleanBtn { Layout.fillWidth: true; Layout.preferredWidth: 42; implicitHeight: 32; leftPadding: 0; rightPadding: 0; text: "→"; onClicked: root.sendVirtualKey(0x4F) }
                    }
                }
            }
        }
    }

    // 轻提示
    Rectangle {
        visible: root.toastText.length > 0
        anchors.bottom: parent.bottom; anchors.bottomMargin: 22; anchors.horizontalCenter: parent.horizontalCenter
        z: 99; height: 32; width: tLbl.implicitWidth + 28; radius: 16
        color: "#EB141311"; border.width: 1; border.color: root.colGoldLine
        Label { id: tLbl; anchors.centerIn: parent; text: root.toastText; color: root.colGoldHi; font.pixelSize: 12 }
    }
}

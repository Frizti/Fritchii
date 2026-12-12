// SPDX-License-Identifier: GPL-3.0-or-later

#include "yuzu/fritchii/fritchii_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <string_view>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QList>
#include <QLocale>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProcess>
#include <QPalette>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QPushButton>
#include <QUrl>
#include <QScrollArea>
#include <QStringList>
#include <QStyleFactory>

#include "common/fs/fs_paths.h"
#include "common/fs/path_util.h"
#include "frontend_common/profile_import.h"
#include "yuzu/fritchii/saves_window.h"
#include "yuzu/user_data_migration.h"
#include "common/logging.h"
#include "common/scm_rev.h"
#include "common/settings.h"
#include "core/core.h"
#include "qt_common/config/shared_translation.h"
#include "qt_common/qt_common.h"
#include "ui_main.h"
#ifdef HAS_RESHADE
#include "video_core/post_processing/fx_preset.h"
#endif

namespace FritchiiUi {
namespace {

// Graphite
const QColor Background{0x11, 0x11, 0x13};
const QColor Raised{0x1b, 0x1b, 0x1f};
const QColor Field{0x18, 0x18, 0x1b};
const QColor Button{0x1f, 0x1f, 0x24};
const QColor Text{0xec, 0xec, 0xf1};
const QColor TextSecondary{0x9a, 0x9a, 0xa8};
const QColor TextDisabled{0x55, 0x55, 0x5f};
const QColor IconIdle{0x6b, 0x6b, 0x78};
const QColor Accent{0xa7, 0x8b, 0xfa};
const QColor OnAccent{0x1c, 0x14, 0x33};

QPalette GraphitePalette() {
    QPalette p;
    p.setColor(QPalette::Window, Background);
    p.setColor(QPalette::WindowText, Text);
    p.setColor(QPalette::Base, Field);
    p.setColor(QPalette::AlternateBase, Raised);
    p.setColor(QPalette::Text, Text);
    p.setColor(QPalette::Button, Button);
    p.setColor(QPalette::ButtonText, Text);
    p.setColor(QPalette::BrightText, Text);
    p.setColor(QPalette::ToolTipBase, Button);
    p.setColor(QPalette::ToolTipText, Text);
    p.setColor(QPalette::PlaceholderText, IconIdle);
    p.setColor(QPalette::Highlight, Accent);
    p.setColor(QPalette::HighlightedText, OnAccent);
    p.setColor(QPalette::Link, Accent);
    p.setColor(QPalette::LinkVisited, Accent);
    p.setColor(QPalette::Light, QColor(0x2e, 0x2e, 0x35));
    p.setColor(QPalette::Midlight, QColor(0x26, 0x26, 0x2c));
    p.setColor(QPalette::Mid, QColor(0x22, 0x22, 0x27));
    p.setColor(QPalette::Dark, QColor(0x0c, 0x0c, 0x0e));
    p.setColor(QPalette::Shadow, QColor(0x05, 0x05, 0x06));
    for (const auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) {
        p.setColor(QPalette::Disabled, role, TextDisabled);
    }
    return p;
}

/// Fusion without the always-on mnemonic underlines.
class GraphiteStyle final : public QProxyStyle {
public:
    GraphiteStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}
    int styleHint(StyleHint hint, const QStyleOption* option, const QWidget* widget,
                  QStyleHintReturn* data) const override {
        if (hint == SH_UnderlineShortcut) {
            return 0;
        }
        return QProxyStyle::styleHint(hint, option, widget, data);
    }
};

// The bundled Qt is a static build without the QtSvg module, so QImageReader
// has no "svg" image handler: every Icon()/Glyph() returned a null pixmap and
// the whole Fritchii UI showed empty squares. The bundled line icons only use
// a tiny SVG subset (<rect>, <circle>, <path> with M/L/H/V/C/S/A/Z), so draw
// them ourselves with QPainter instead of depending on a plugin.
namespace {

constexpr qreal SvgPi = 3.14159265358979323846;

QString SvgAttr(const QString& tag, const QString& name) {
    const QRegularExpression re(QStringLiteral("\\b%1\\s*=\\s*\"([^\"]*)\"").arg(name));
    const auto match = re.match(tag);
    return match.hasMatch() ? match.captured(1) : QString();
}

qreal SvgNumber(const QString& value, qreal fallback) {
    bool ok = false;
    const qreal result = value.toDouble(&ok);
    return ok ? result : fallback;
}

QColor SvgColor(const QString& value, const QColor& current) {
    if (value.isEmpty() || value == QStringLiteral("none")) {
        return {};
    }
    if (value == QStringLiteral("currentColor")) {
        return current;
    }
    return QColor(value);
}

// Reads one floating point number; returns false when the next character is a
// command letter (or the end of the data).
bool SvgReadNumber(const QString& d, int& pos, qreal& out) {
    while (pos < d.size() && (d.at(pos).isSpace() || d.at(pos) == QLatin1Char(','))) {
        ++pos;
    }
    if (pos >= d.size()) {
        return false;
    }
    const int start = pos;
    if (d.at(pos) == QLatin1Char('+') || d.at(pos) == QLatin1Char('-')) {
        ++pos;
    }
    while (pos < d.size() && d.at(pos).isDigit()) {
        ++pos;
    }
    if (pos < d.size() && d.at(pos) == QLatin1Char('.')) {
        ++pos;
        while (pos < d.size() && d.at(pos).isDigit()) {
            ++pos;
        }
    }
    if (pos < d.size() && (d.at(pos) == QLatin1Char('e') || d.at(pos) == QLatin1Char('E'))) {
        ++pos;
        if (pos < d.size() &&
            (d.at(pos) == QLatin1Char('+') || d.at(pos) == QLatin1Char('-'))) {
            ++pos;
        }
        while (pos < d.size() && d.at(pos).isDigit()) {
            ++pos;
        }
    }
    if (pos == start) {
        return false;
    }
    out = d.mid(start, pos - start).toDouble();
    return true;
}

qreal SvgVectorAngle(qreal ux, qreal uy, qreal vx, qreal vy) {
    const qreal len = std::sqrt((ux * ux + uy * uy) * (vx * vx + vy * vy));
    qreal angle = std::acos(qBound(-1.0, len > 0 ? (ux * vx + uy * vy) / len : 0.0, 1.0));
    if (ux * vy - uy * vx < 0) {
        angle = -angle;
    }
    return angle;
}

// SVG arc -> cubic bezier segments (F.6.5 of the SVG spec).
void SvgArcTo(QPainterPath& path, qreal rx, qreal ry, qreal rotation, bool large_arc,
              bool sweep, qreal x, qreal y, qreal& cur_x, qreal& cur_y) {
    if (rx == 0 || ry == 0 || (cur_x == x && cur_y == y)) {
        path.lineTo(x, y);
        cur_x = x;
        cur_y = y;
        return;
    }
    rx = std::abs(rx);
    ry = std::abs(ry);
    const qreal phi = rotation * SvgPi / 180.0;
    const qreal cp = std::cos(phi), sp = std::sin(phi);
    const qreal dx2 = (cur_x - x) / 2.0, dy2 = (cur_y - y) / 2.0;
    const qreal x1p = cp * dx2 + sp * dy2;
    const qreal y1p = -sp * dx2 + cp * dy2;
    const qreal lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
    if (lambda > 1) {
        const qreal s = std::sqrt(lambda);
        rx *= s;
        ry *= s;
    }
    const qreal num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p;
    const qreal den = rx * rx * y1p * y1p + ry * ry * x1p * x1p;
    const qreal coef = (large_arc == sweep ? -1.0 : 1.0) *
                       std::sqrt(qMax(0.0, den > 0 ? num / den : 0.0));
    const qreal cxp = coef * (rx * y1p) / ry;
    const qreal cyp = coef * (-ry * x1p) / rx;
    const qreal cx = cp * cxp - sp * cyp + (cur_x + x) / 2.0;
    const qreal cy = sp * cxp + cp * cyp + (cur_y + y) / 2.0;
    const qreal ux = (x1p - cxp) / rx, uy = (y1p - cyp) / ry;
    const qreal vx = (-x1p - cxp) / rx, vy = (-y1p - cyp) / ry;
    const qreal theta1 = SvgVectorAngle(1, 0, ux, uy);
    qreal dtheta = SvgVectorAngle(ux, uy, vx, vy);
    if (!sweep && dtheta > 0) {
        dtheta -= 2 * SvgPi;
    } else if (sweep && dtheta < 0) {
        dtheta += 2 * SvgPi;
    }
    const int segments = qMax(1, qCeil(std::abs(dtheta) / (SvgPi / 2)));
    for (int i = 0; i < segments; ++i) {
        const qreal t1 = theta1 + dtheta * i / segments;
        const qreal t2 = theta1 + dtheta * (i + 1) / segments;
        const qreal alpha = 4.0 / 3.0 * std::tan((t2 - t1) / 4.0);
        const auto point = [&](qreal t) {
            return QPointF(cx + rx * cp * std::cos(t) - ry * sp * std::sin(t),
                           cy + rx * sp * std::cos(t) + ry * cp * std::sin(t));
        };
        const auto derivative = [&](qreal t) {
            return QPointF(-rx * cp * std::sin(t) - ry * sp * std::cos(t),
                           -rx * sp * std::sin(t) + ry * cp * std::cos(t));
        };
        path.cubicTo(point(t1) + derivative(t1) * alpha,
                     point(t2) - derivative(t2) * alpha, point(t2));
    }
    cur_x = x;
    cur_y = y;
}

QPainterPath SvgParsePath(const QString& d) {
    QPainterPath path;
    int pos = 0;
    QChar command;
    qreal x = 0, y = 0, sub_x = 0, sub_y = 0;
    QPointF last_cubic_ctrl;
    bool last_was_cubic = false;

    while (pos < d.size()) {
        while (pos < d.size() && (d.at(pos).isSpace() || d.at(pos) == QLatin1Char(','))) {
            ++pos;
        }
        if (pos >= d.size()) {
            break;
        }
        if (d.at(pos).isLetter()) {
            command = d.at(pos);
            ++pos;
        }
        if (command.isNull()) {
            break;
        }
        const bool relative = command.isLower();
        const QChar c = command.toUpper();
        if (c == QLatin1Char('Z')) {
            path.closeSubpath();
            x = sub_x;
            y = sub_y;
            last_was_cubic = false;
            command = QChar();
            continue;
        }
        int count = 0;
        switch (c.unicode()) {
        case 'H':
        case 'V':
            count = 1;
            break;
        case 'M':
        case 'L':
        case 'T':
            count = 2;
            break;
        case 'S':
        case 'Q':
            count = 4;
            break;
        case 'C':
            count = 6;
            break;
        case 'A':
            count = 7;
            break;
        default:
            command = QChar();
            continue;
        }
        qreal v[7] = {0, 0, 0, 0, 0, 0, 0};
        bool complete = true;
        for (int i = 0; i < count; ++i) {
            if (!SvgReadNumber(d, pos, v[i])) {
                complete = false;
                break;
            }
        }
        if (!complete) {
            command = QChar();
            continue;
        }
        const auto ax = [&](qreal value) { return relative ? x + value : value; };
        const auto ay = [&](qreal value) { return relative ? y + value : value; };
        switch (c.unicode()) {
        case 'M': {
            x = ax(v[0]);
            y = ay(v[1]);
            path.moveTo(x, y);
            sub_x = x;
            sub_y = y;
            last_cubic_ctrl = QPointF(x, y);
            last_was_cubic = false;
            // Extra coordinate pairs after M are implicit line-tos.
            command = relative ? QChar(u'l') : QChar(u'L');
            break;
        }
        case 'L':
        case 'T': {
            x = ax(v[0]);
            y = ay(v[1]);
            if (c == QLatin1Char('T')) {
                path.quadTo(last_cubic_ctrl, QPointF(x, y));
            } else {
                path.lineTo(x, y);
            }
            last_cubic_ctrl = QPointF(x, y);
            last_was_cubic = false;
            break;
        }
        case 'H':
            x = ax(v[0]);
            path.lineTo(x, y);
            last_cubic_ctrl = QPointF(x, y);
            last_was_cubic = false;
            break;
        case 'V':
            y = ay(v[0]);
            path.lineTo(x, y);
            last_cubic_ctrl = QPointF(x, y);
            last_was_cubic = false;
            break;
        case 'C': {
            const QPointF c1(ax(v[0]), ay(v[1]));
            const QPointF c2(ax(v[2]), ay(v[3]));
            x = ax(v[4]);
            y = ay(v[5]);
            path.cubicTo(c1, c2, QPointF(x, y));
            last_cubic_ctrl = c2;
            last_was_cubic = true;
            break;
        }
        case 'S': {
            const QPointF c1 = last_was_cubic ? 2.0 * QPointF(x, y) - last_cubic_ctrl
                                             : QPointF(x, y);
            const QPointF c2(ax(v[0]), ay(v[1]));
            x = ax(v[2]);
            y = ay(v[3]);
            path.cubicTo(c1, c2, QPointF(x, y));
            last_cubic_ctrl = c2;
            last_was_cubic = true;
            break;
        }
        case 'Q': {
            const QPointF ctrl(ax(v[0]), ay(v[1]));
            x = ax(v[2]);
            y = ay(v[3]);
            path.quadTo(ctrl, QPointF(x, y));
            last_cubic_ctrl = ctrl;
            last_was_cubic = false;
            break;
        }
        case 'A':
            SvgArcTo(path, v[0], v[1], v[2], v[3] != 0, v[4] != 0, ax(v[5]), ay(v[6]), x, y);
            last_cubic_ctrl = QPointF(x, y);
            last_was_cubic = false;
            break;
        }
    }
    return path;
}

} // namespace

QPixmap RenderSvg(QByteArray svg, const QColor& color, int px) {
    svg.replace("currentColor", color.name().toLatin1());
    const QString xml = QString::fromUtf8(svg);
    const qreal ratio = qApp->devicePixelRatio();
    const int size = qMax(1, qRound(qreal(px) * ratio));

    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const QRegularExpression root_re(QStringLiteral("<svg\\b([^>]*)>"));
    const QString root = root_re.match(xml).captured(1);
    const QString view_box = SvgAttr(root, QStringLiteral("viewBox"));
    qreal vb_x = 0, vb_y = 0, vb_w = 24, vb_h = 24;
    if (!view_box.isEmpty()) {
        const QStringList parts = view_box.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() == 4) {
            vb_x = parts[0].toDouble();
            vb_y = parts[1].toDouble();
            vb_w = parts[2].toDouble();
            vb_h = parts[3].toDouble();
        }
    }
    if (vb_w <= 0 || vb_h <= 0) {
        vb_w = vb_h = 24;
    }
    const qreal stroke_width = SvgNumber(SvgAttr(root, QStringLiteral("stroke-width")), 1.8);
    const QColor root_stroke = SvgColor(SvgAttr(root, QStringLiteral("stroke")), color);
    const QColor root_fill = SvgColor(SvgAttr(root, QStringLiteral("fill")), color);

    struct Shape {
        QPainterPath path;
        QColor fill;
        QColor stroke;
    };
    QList<Shape> shapes;
    const QRegularExpression element_re(QStringLiteral("<(rect|circle|path)\\b([^>]*)/?>"));
    auto it = element_re.globalMatch(xml);
    while (it.hasNext()) {
        const auto match = it.next();
        const QString tag = match.captured(2);
        QPainterPath shape_path;
        if (match.captured(1) == QLatin1String("rect")) {
            const qreal x = SvgNumber(SvgAttr(tag, QStringLiteral("x")), 0);
            const qreal y = SvgNumber(SvgAttr(tag, QStringLiteral("y")), 0);
            const qreal w = SvgNumber(SvgAttr(tag, QStringLiteral("width")), 0);
            const qreal h = SvgNumber(SvgAttr(tag, QStringLiteral("height")), 0);
            const qreal rx = SvgNumber(SvgAttr(tag, QStringLiteral("rx")), 0);
            shape_path.addRoundedRect(QRectF(x, y, w, h), rx, rx);
        } else if (match.captured(1) == QLatin1String("circle")) {
            const qreal cx = SvgNumber(SvgAttr(tag, QStringLiteral("cx")), 0);
            const qreal cy = SvgNumber(SvgAttr(tag, QStringLiteral("cy")), 0);
            const qreal r = SvgNumber(SvgAttr(tag, QStringLiteral("r")), 0);
            shape_path.addEllipse(QRectF(cx - r, cy - r, 2 * r, 2 * r));
        } else {
            shape_path = SvgParsePath(SvgAttr(tag, QStringLiteral("d")));
        }
        const QString fill_attr = SvgAttr(tag, QStringLiteral("fill"));
        const QString stroke_attr = SvgAttr(tag, QStringLiteral("stroke"));
        shapes.append({shape_path,
                       fill_attr.isEmpty() ? root_fill : SvgColor(fill_attr, color),
                       stroke_attr.isEmpty() ? root_stroke : SvgColor(stroke_attr, color)});
    }

    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.scale(size / vb_w, size / vb_h);
    painter.translate(-vb_x, -vb_y);
    for (const Shape& shape : shapes) {
        if (shape.fill.isValid()) {
            painter.fillPath(shape.path, shape.fill);
        }
        if (shape.stroke.isValid()) {
            QPen pen(shape.stroke, stroke_width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter.strokePath(shape.path, pen);
        }
    }
    painter.end();

    QPixmap pixmap = QPixmap::fromImage(image);
    pixmap.setDevicePixelRatio(ratio);
    return pixmap;
}

void Rename(QAction* action, const QString& text) {
    if (action) {
        action->setText(text);
    }
}

} // namespace

bool Enabled() {
    static const bool enabled = [] {
        if (qEnvironmentVariableIntValue("FRITCHII_CLASSIC_UI") != 0) {
            return false;
        }
        return std::string_view{Common::g_build_name} == "Fritchii";
    }();
    return enabled;
}

bool ApplyTheme() {
    if (!Enabled()) {
        return false;
    }
    static bool once = false;
    if (!once) {
        once = true;
        QFontDatabase::addApplicationFont(QStringLiteral(":/fritchii/fonts/Inter-Regular.ttf"));
        QFontDatabase::addApplicationFont(QStringLiteral(":/fritchii/fonts/Inter-Medium.ttf"));
        QApplication::setStyle(new GraphiteStyle);
    }
    QFont font(QStringLiteral("Inter"));
    font.setPixelSize(14);
    QApplication::setFont(font);
    QApplication::setPalette(GraphitePalette());
    // Folder and refresh icons come from the dark icon set.
    QIcon::setThemeName(QStringLiteral("colorful_dark"));

    QFile qss(QStringLiteral(":/fritchii/style.qss"));
    if (qss.open(QFile::ReadOnly | QFile::Text)) {
        qApp->setStyleSheet(QString::fromUtf8(qss.readAll()));
    }
    return true;
}

QIcon IconTinted(const QString& name, const QColor& color, int px) {
    QFile file(QStringLiteral(":/fritchii/icons/%1.svg").arg(name));
    if (!file.open(QFile::ReadOnly)) {
        return {};
    }
    return QIcon(RenderSvg(file.readAll(), color, px));
}

QIcon Icon(const QString& name, int px) {
    QFile file(QStringLiteral(":/fritchii/icons/%1.svg").arg(name));
    if (!file.open(QFile::ReadOnly)) {
        return {};
    }
    const QByteArray svg = file.readAll();
    QIcon icon;
    const QPixmap idle = RenderSvg(svg, IconIdle, px);
    const QPixmap hover = RenderSvg(svg, Text, px);
    const QPixmap on = RenderSvg(svg, Accent, px);
    icon.addPixmap(idle, QIcon::Normal, QIcon::Off);
    icon.addPixmap(hover, QIcon::Active, QIcon::Off);
    icon.addPixmap(on, QIcon::Normal, QIcon::On);
    icon.addPixmap(on, QIcon::Active, QIcon::On);
    return icon;
}

QIcon Glyph(const QString& name, unsigned rgb, int px) {
    QFile file(QStringLiteral(":/fritchii/icons/%1.svg").arg(name));
    if (!file.open(QFile::ReadOnly)) {
        return {};
    }
    return QIcon(RenderSvg(file.readAll(), QColor::fromRgb(rgb), px));
}

void RestructureMenus(Ui::MainWindow& ui, QMainWindow& window, const MenuHooks& hooks) {
    const auto tr = [](const char* text) { return QObject::tr(text); };

    // File: open, install, folders, settings, exit.
    ui.menuOpen_Eden_Folders->removeAction(ui.action_Log_Folder);
    QMenu* file = ui.menu_File;
    file->clear();
    file->addAction(ui.action_Load_File);
    file->addAction(ui.action_Load_Folder);
    file->addMenu(ui.menu_recent_files);
    file->addSeparator();
    file->addAction(ui.action_Install_File_NAND);
    file->addSeparator();
    file->addMenu(ui.menuOpen_Eden_Folders);
    file->addSeparator();
    file->addAction(ui.action_Configure);
    file->addSeparator();
    file->addAction(ui.action_Exit);

    // Game (was Emulation): pause, stop, restart, shaders, game settings.
    ui.menu_Emulation->setTitle(tr("&Game"));
    ui.menu_Emulation->removeAction(ui.action_Configure);

    // View: window, bars, game list, window size, effects, debugging.
    QMenu* view = ui.menu_View;
    view->clear();
    view->addAction(ui.action_Fullscreen);
    view->addAction(ui.action_Single_Window_Mode);
    view->addSeparator();
    view->addAction(ui.action_Show_Performance_Overlay);
    view->addAction(ui.action_Show_Frame_Times);
    view->addAction(ui.action_Show_Status_Bar);
    view->addAction(ui.action_Show_Filter_Bar);
    view->addSeparator();
    ui.menu_Game_List_Mode->addSeparator();
    ui.menu_Game_List_Mode->addMenu(ui.menuGame_Icon_Size);
    ui.menu_Game_List_Mode->addAction(ui.action_Show_Game_Name);
    view->addMenu(ui.menu_Game_List_Mode);
    view->addMenu(ui.menu_Reset_Window_Size);
    view->addSeparator();
    view->addAction(ui.action_Post_Processing_Shaders);
    view->addMenu(ui.menu_View_Debugging);

    // Tools: setup tools first; Amiibo; rarely used things under Advanced.
    QMenu* tools = ui.menu_Tools;
    tools->clear();
    tools->addAction(ui.action_Install_Keys);
    tools->addMenu(ui.menuInstall_Firmware);
    tools->addAction(ui.action_Verify_installed_contents);
    tools->addAction(ui.action_Data_Manager);
    tools->addSeparator();
    tools->addAction(ui.action_Capture_Screenshot);
    tools->addMenu(ui.menu_Create_Shortcuts);
    tools->addSeparator();
    QMenu* amiibo = ui.menu_cabinet_applet;
    QAction* first_cabinet = amiibo->actions().value(0);
    amiibo->insertAction(first_cabinet, ui.action_Load_Amiibo);
    amiibo->insertSeparator(first_cabinet);
    tools->addMenu(amiibo);
    QMenu* advanced = new QMenu(tr("Ad&vanced"), tools);
    advanced->addMenu(ui.menu_Applets);
    advanced->addMenu(ui.menuTAS);
    advanced->addMenu(ui.menu_Multiplayer);
    advanced->addSeparator();
    advanced->addAction(ui.action_Enable_Overlay_Applet);
    tools->addMenu(advanced);
    ui.menubar->removeAction(ui.menu_Multiplayer->menuAction());

    // Help: the log first; the original mods page leaves the menu.
    auto* export_log = new QAction(tr("&Export Log..."), &window);
    QObject::connect(export_log, &QAction::triggered, &window, hooks.export_log);
    ui.menu_Help->removeAction(ui.action_Open_Mods_Page);
    QAction* first_help = ui.menu_Help->actions().value(0);
    auto* whats_new = new QAction(tr("What's &New"), &window);
    QObject::connect(whats_new, &QAction::triggered, &window, hooks.whats_new);
    auto* delete_cache = new QAction(tr("&Delete Shader Cache..."), &window);
    QObject::connect(delete_cache, &QAction::triggered, &window, hooks.delete_shader_cache);
    ui.menu_Help->insertAction(first_help, export_log);
    ui.menu_Help->insertAction(first_help, ui.action_Log_Folder);
    ui.menu_Help->insertAction(first_help, delete_cache);
    ui.menu_Help->insertSeparator(first_help);
    ui.menu_Help->insertAction(first_help, whats_new);
    auto* discord = new QAction(Icon(QStringLiteral("community"), 16), tr("Fritchii &Discord"), &window);
    QObject::connect(discord, &QAction::triggered, &window, [] { OpenDiscord(); });
    auto* donate = new QAction(Icon(QStringLiteral("heart"), 16), tr("D&onate"), &window);
    QObject::connect(donate, &QAction::triggered, &window, [] { OpenDonate(); });
    ui.menu_Help->insertAction(first_help, discord);
    ui.menu_Help->insertAction(first_help, donate);
    // v5.8.1: copy a profile again after the first launch's automatic import (a player whose
    // newest saves were in Lichii 150+'s folder got the older eden copy).
    auto* copy_data = new QAction(tr("&Copy Data from Eden or Lichii..."), &window);
    QObject::connect(copy_data, &QAction::triggered, &window, [&window] { CopyDataFromOldFolder(window); });
    ui.menu_Help->insertAction(first_help, copy_data);
    // v5.8.3: export, import and copy saves between Fritchii, Eden and Lichii.
    auto* saves = new QAction(tr("Sa&ves..."), &window);
    QObject::connect(saves, &QAction::triggered, &window, [&window] {
        ShowSavesWindow(&window,
                        [] { return QtCommon::system && QtCommon::system->IsPoweredOn(); });
    });
    ui.menu_Help->insertAction(copy_data, saves);

    // Plain names.
    ui.menu_recent_files->setTitle(tr("Open &Recent"));
    ui.menuOpen_Eden_Folders->setTitle(tr("Open &Folder"));
    ui.menu_Game_List_Mode->setTitle(tr("Game &List"));
    ui.menuGame_Icon_Size->setTitle(tr("&Icon Size"));
    ui.menu_Reset_Window_Size->setTitle(tr("&Window Size"));
    ui.menu_Create_Shortcuts->setTitle(tr("Create &Shortcut"));
    Rename(ui.action_Load_File, tr("&Open Game..."));
    Rename(ui.action_Load_Folder, tr("Open &Extracted Game..."));
    Rename(ui.action_Install_File_NAND, tr("&Install Update or DLC..."));
    Rename(ui.action_Configure, tr("&Settings..."));
    Rename(ui.action_Configure_Current_Game, tr("Game &Settings..."));
    Rename(ui.action_Root_Data_Folder, tr("&Data"));
    Rename(ui.action_NAND_Folder, tr("&NAND"));
    Rename(ui.action_SDMC_Folder, tr("&SD Card"));
    Rename(ui.action_Mod_Folder, tr("&Mods"));
    Rename(ui.action_Log_Folder, tr("Open &Log Folder"));
    Rename(ui.action_Reset_Window_Size_720, tr("&720p"));
    Rename(ui.action_Reset_Window_Size_900, tr("&900p"));
    Rename(ui.action_Reset_Window_Size_1080, tr("&1080p"));
    Rename(ui.action_Tree_View, tr("&List"));
    Rename(ui.action_Grid_View, tr("&Grid"));
    Rename(ui.action_Carousel_View, tr("&Carousel"));
    Rename(ui.action_Show_Game_Name, tr("Show Game &Names"));
    Rename(ui.action_Show_Performance_Overlay, tr("&Performance Overlay"));
    Rename(ui.action_Show_Frame_Times, tr("Overlay &Frame Times"));
    Rename(ui.action_Show_Status_Bar, tr("&Status Bar"));
    Rename(ui.action_Show_Filter_Bar, tr("Search &Bar"));
    Rename(ui.action_Single_Window_Mode, tr("Single &Window"));
    Rename(ui.action_Enable_Overlay_Applet, tr("&Overlay Display Applet"));
    Rename(ui.action_Data_Manager, tr("&Data Manager..."));
    Rename(ui.action_Capture_Screenshot, tr("Take &Screenshot"));
    Rename(ui.action_Load_Amiibo, tr("&Load or Remove Amiibo..."));
    Rename(ui.action_Firmware_From_Folder, tr("From &Folder..."));
    Rename(ui.action_Firmware_From_ZIP, tr("From &ZIP..."));
    Rename(ui.action_About, tr("&About Fritchii"));
    Rename(ui.action_Eden_Dependencies, tr("&Open-Source Components"));
}

QPushButton* MakeGraphicsButton(QWidget* parent, GraphicsHooks hooks) {
    auto* button = new QPushButton(QObject::tr("GRAPHICS"), parent);
    button->setObjectName(QStringLiteral("TogglableStatusBarButton"));
    button->setFocusPolicy(Qt::NoFocus);

    QObject::connect(button, &QPushButton::clicked, button, [button, hooks] {
        QMenu menu(button);
        const auto add_choices = [&menu, &hooks](const QString& title, const auto& texts,
                                                 auto current, auto apply, bool enabled) {
            QMenu* sub = menu.addMenu(title);
            sub->setEnabled(enabled);
            auto* group = new QActionGroup(sub);
            for (const auto& [value, text] : texts) {
                QAction* action = sub->addAction(text);
                action->setCheckable(true);
                action->setChecked(value == current);
                group->addAction(action);
                QObject::connect(action, &QAction::triggered, sub, [apply, value = value, hooks] {
                    apply(value);
                    hooks.refresh();
                });
            }
        };

        std::map<Settings::RendererBackend, QString> renderers;
        for (const auto& [backend, text] : ConfigurationShared::renderer_backend_texts_map) {
            if (backend != Settings::RendererBackend::Null) {
                renderers.emplace(backend, text);
            }
        }
        add_choices(
            QObject::tr("&Renderer"), renderers, Settings::values.renderer_backend.GetValue(),
            [](Settings::RendererBackend backend) {
                Settings::values.renderer_backend.SetValue(backend);
            },
            !hooks.renderer_locked());
        add_choices(
            QObject::tr("GPU &Accuracy"), ConfigurationShared::gpu_accuracy_texts_map,
            Settings::values.gpu_accuracy.GetValue(),
            [](Settings::GpuAccuracy accuracy) {
                Settings::values.gpu_accuracy.SetValue(accuracy);
                QtCommon::system->ApplySettings();
            },
            true);
        add_choices(
            QObject::tr("Upscaling &Filter"), ConfigurationShared::scaling_filter_texts_map,
            Settings::values.scaling_filter.GetValue(),
            [](Settings::ScalingFilter filter) { Settings::values.scaling_filter.SetValue(filter); },
            true);
        add_choices(
            QObject::tr("Anti-&Aliasing"), ConfigurationShared::anti_aliasing_texts_map,
            Settings::values.anti_aliasing.GetValue(),
            [](Settings::AntiAliasing mode) { Settings::values.anti_aliasing.SetValue(mode); },
            true);
#ifdef HAS_RESHADE
        QMenu* effects = menu.addMenu(QObject::tr("&Effects"));
        auto* effects_group = new QActionGroup(effects);
        const bool fx_on = Settings::values.post_shader_enabled.GetValue();
        const std::string active = VideoCore::GetActiveFxPreset();
        QAction* off = effects->addAction(QObject::tr("Off"));
        off->setCheckable(true);
        off->setChecked(!fx_on);
        effects_group->addAction(off);
        QObject::connect(off, &QAction::triggered, effects, [hooks] {
            Settings::values.post_shader_enabled.SetValue(false);
            hooks.refresh();
        });
        for (const auto& preset : VideoCore::GetFxPresetCatalog()) {
            QAction* action = effects->addAction(QString::fromStdString(preset.name));
            action->setCheckable(true);
            action->setChecked(fx_on && preset.name == active);
            effects_group->addAction(action);
            QObject::connect(action, &QAction::triggered, effects, [name = preset.name, hooks] {
                VideoCore::ApplyFxPreset(name);
                Settings::values.post_shader_enabled.SetValue(true);
                hooks.refresh();
            });
        }
        if (hooks.open_effects) {
            effects->addSeparator();
            effects->addAction(QObject::tr("Configure Effects..."), effects, hooks.open_effects);
        }
#endif
        menu.addSeparator();
        menu.addAction(QObject::tr("More Settings..."), &menu, hooks.open_settings);

        const QSize size = menu.sizeHint();
        menu.exec(button->mapToGlobal(QPoint(0, -size.height())));
    });
    return button;
}

QWidget* SettingsPage(QWidget* page) {
    if (!Enabled() || !page) {
        return page;
    }
    // One scroll area per page, kept on the page (it lives as long as the page's dialog).
    if (auto* area = qobject_cast<QScrollArea*>(page->property("FritchiiScroll").value<QObject*>())) {
        return area;
    }
    auto* area = new QScrollArea;
    area->setFrameShape(QFrame::NoFrame);
    area->setWidgetResizable(true);
    area->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    area->setWidget(page);
    area->setAccessibleName(page->accessibleName());
    page->setProperty("FritchiiScroll", QVariant::fromValue<QObject*>(area));
    return area;
}

const char* LoadingBarStyle() {
    return R"(
QProgressBar {
  background-color: rgba(255, 255, 255, 30);
  border: none;
  border-radius: 3px;
  max-height: 6px;
}
QProgressBar::chunk {
  background-color: #a78bfa;
  border-radius: 3px;
})";
}

namespace {
constexpr int KeptSettingsBackups = 10;
constexpr const char* BackupFolderFormat = "yyyy-MM-dd HHmmss";

QString ConfigDirPath() {
    return QString::fromStdString(Common::FS::PathToUTF8String(
        Common::FS::GetEdenPath(Common::FS::EdenPath::ConfigDir)));
}

bool CopyDirFiles(const QString& from, const QString& to) {
    const QDir source(from);
    if (!source.exists()) {
        return true;
    }
    if (!QDir().mkpath(to)) {
        return false;
    }
    bool ok = true;
    for (const QString& name : source.entryList(QDir::Files)) {
        QFile::remove(QDir(to).filePath(name));
        ok &= QFile::copy(source.filePath(name), QDir(to).filePath(name));
    }
    return ok;
}
} // namespace

QString BackupSettings() {
    const QDir config(ConfigDirPath());
    const QString folder =
        config.filePath(QStringLiteral("backups/") +
                        QDateTime::currentDateTime().toString(QString::fromLatin1(BackupFolderFormat)));
    if (!QDir().mkpath(folder)) {
        LOG_WARNING(Frontend, "Settings backup: cannot create {}", folder.toStdString());
        return {};
    }
    bool ok = true;
    for (const QString name : {QStringLiteral("qt-config.ini"), QStringLiteral("frizti.ini")}) {
        if (config.exists(name)) {
            ok &= QFile::copy(config.filePath(name), QDir(folder).filePath(name));
        }
    }
    ok &= CopyDirFiles(config.filePath(QStringLiteral("custom")),
                       QDir(folder).filePath(QStringLiteral("custom")));
    LOG_INFO(Frontend, "Settings backup {}: {}", folder.toStdString(), ok ? "saved" : "incomplete");
    // Keep the newest few.
    const auto backups = SettingsBackups();
    for (size_t i = KeptSettingsBackups; i < backups.size(); ++i) {
        QDir(backups[i].first).removeRecursively();
    }
    return ok ? folder : QString{};
}

std::vector<std::pair<QString, QString>> SettingsBackups() {
    const QDir root(QDir(ConfigDirPath()).filePath(QStringLiteral("backups")));
    std::vector<std::pair<QString, QString>> backups;
    // Folder names sort by time.
    const QStringList names = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    for (const QString& name : names) {
        const QDateTime when =
            QDateTime::fromString(name, QString::fromLatin1(BackupFolderFormat));
        if (!when.isValid() || !QFile::exists(QDir(root.filePath(name)).filePath(QStringLiteral("qt-config.ini")))) {
            continue;
        }
        backups.emplace_back(root.filePath(name),
                             QLocale().toString(when, QStringLiteral("d MMM yyyy, HH:mm")));
    }
    return backups;
}

bool RestoreSettingsFiles(const QString& backup) {
    const QDir config(ConfigDirPath());
    const QDir from(backup);
    if (!from.exists(QStringLiteral("qt-config.ini"))) {
        return false;
    }
    bool ok = true;
    for (const QString name : {QStringLiteral("qt-config.ini"), QStringLiteral("frizti.ini")}) {
        if (from.exists(name)) {
            QFile::remove(config.filePath(name));
            ok &= QFile::copy(from.filePath(name), config.filePath(name));
        }
    }
    QDir(config.filePath(QStringLiteral("custom"))).removeRecursively();
    ok &= CopyDirFiles(from.filePath(QStringLiteral("custom")),
                       config.filePath(QStringLiteral("custom")));
    LOG_INFO(Frontend, "Settings restored from {}: {}", backup.toStdString(), ok ? "done" : "incomplete");
    return ok;
}

QString& PendingSettingsRestore() {
    static QString pending;
    return pending;
}

void OpenDiscord() {
    QDesktopServices::openUrl(QUrl(QString::fromLatin1(DiscordInvite)));
}

void CopyDataFromOldFolder(QMainWindow& window) {
    namespace fs = std::filesystem;
    using namespace Common::FS;
    if (IsPortableMode()) {
        QMessageBox::information(&window, QStringLiteral("Fritchii"),
                                 QObject::tr("This Fritchii keeps its data in the user folder next to "
                                    "fritchii.exe."));
        return;
    }
    const bool any = std::ranges::any_of(
        std::array{LegacyEdenDir, LichiiDir, YuzuDir, SuyuDir, SudachiDir, CitronDir},
        [](EmuPath path) { return fs::is_directory(GetLegacyPath(path)); });
    if (!any) {
        QMessageBox::information(&window, QStringLiteral("Fritchii"),
                                 QObject::tr("No eden or lichii folder was found in %APPDATA%."));
        return;
    }
    // The same dialog as the first launch (v5.8.2): which folder, and saves / settings / mods.
    const auto choice = UserDataMigrator::AskImport(&window, true);
    if (!choice) {
        return;
    }
    try {
        FrontendCommon::RequestProfileImport(choice->Serialize());
    } catch (const std::exception& error) {
        QMessageBox::warning(&window, QStringLiteral("Fritchii"), QString::fromUtf8(error.what()));
        return;
    }
    // The copy runs when Fritchii starts, before anything reads the settings.
    QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp, [] {
        QProcess::startDetached(QCoreApplication::applicationFilePath(), {});
    });
    window.close();
}

void OpenDonate() {
    QDesktopServices::openUrl(QUrl(QString::fromLatin1(DonateLink)));
}

namespace {
QString OcarinaGameConfigPath() {
    return QDir(ConfigDirPath()).filePath(QStringLiteral("custom/0400486024DEC000.ini"));
}
} // namespace

QStringList OcarinaGameOverrides() {
    QFile file(OcarinaGameConfigPath());
    QStringList names;
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return names;
    }
    const QString suffix = QStringLiteral("\\use_global=false");
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        // The memory layout is Fritchii's own while a Switch 2 game runs (12 GB, core.cpp), and
        // saving Game Settings during play could store it as OoT's: never the player's choice,
        // so it doesn't count (players read the banner as "my settings changed", 2026-11-11).
        if (line.endsWith(suffix) && !line.contains(QStringLiteral("memory_layout_mode"))) {
            names << line.chopped(suffix.size());
        }
    }
    return names;
}

bool ClearOcarinaGameOverrides() {
    QFile file(OcarinaGameConfigPath());
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QByteArray text = file.readAll();
    file.close();
    text.replace("\\use_global=false", "\\use_global=true");
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const bool ok = file.write(text) == text.size();
    LOG_INFO(Frontend, "Ocarina of Time's game-specific settings back on the global ones: {}",
             ok ? "done" : "failed");
    return ok;
}

} // namespace FritchiiUi

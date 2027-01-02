/*
 * resources.cpp - 加载编译进程序的原版目录并按系统选择字体。
 */
#include "ui/resources.h"
#include "ui/appearance.h"
#include <QCoreApplication>
#include <QEvent>
#include <QPointer>
#include <QTranslator>
#include <QFile>
#include <QJsonDocument>

static QString language = "zh";

namespace {
class StandardText final : public QTranslator {
public:
    using QTranslator::QTranslator;

    /**
     * isEmpty() - 声明存在内置的标准控件翻译
     *
     * Return: 始终为假。
     */
    bool isEmpty() const override { return false; }

    /**
     * translate() - 仅翻译 Qt 标准按钮与编辑菜单，保留快捷键
     * @context: Qt 翻译上下文
     * @source: 以零结尾的英文原文
     * @hint: 额外消歧文本，未使用
     * @count: 复数数量，带数量的文本交给其他翻译器
     *
     * Return: 已匹配的本地化文本，未匹配时返回空字符串。
     */
    QString translate(const char *context, const char *source, const char *hint, int count) const override
    {
        Q_UNUSED(hint);
        if (uiLanguage() == "en" || !context || !source || count >= 0)
            return {};
        const auto scope = QLatin1StringView(context);
        if (scope != "QPlatformTheme" && scope != "QDialogButtonBox" && scope != "QMessageBox"
            && scope != "QLineEdit" && scope != "QWidgetTextControl")
            return {};
        static const QHash<QString, QPair<QString, QString>> words{
            {"OK", {"确定", "確定"}}, {"Cancel", {"取消", "取消"}},
            {"Save", {"保存", "儲存"}}, {"Discard", {"不保存", "不儲存"}},
            {"Close", {"关闭", "關閉"}}, {"Open", {"打开", "開啟"}},
            {"Apply", {"应用", "套用"}}, {"Reset", {"重置", "重設"}},
            {"Yes", {"是", "是"}}, {"No", {"否", "否"}}, {"Retry", {"重试", "重試"}},
            {"Undo", {"撤销", "復原"}}, {"Redo", {"重做", "重做"}},
            {"Cut", {"剪切", "剪下"}}, {"Copy", {"复制", "複製"}},
            {"Paste", {"粘贴", "貼上"}}, {"Delete", {"删除", "刪除"}},
            {"Select All", {"全选", "全選"}}
        };
        auto key = QString::fromLatin1(source);
        const int mnemonic = key.indexOf('&');
        const auto letter = mnemonic >= 0 ? key.mid(mnemonic + 1, 1).toUpper() : QString();
        const auto found = words.constFind(key.remove('&'));
        if (found == words.cend())
            return {};
        const auto text = uiLanguage() == "zh_tw" ? found->second : found->first;
        return letter.isEmpty() ? text : text + "(&" + letter + ")";
    }
};
}


const QJsonObject &catalog()
{
    static const QJsonObject data = [] {
        QFile file(":/catalog.json");
        if (!file.open(QIODevice::ReadOnly))
            qFatal("Missing catalog.json");
        return QJsonDocument::fromJson(file.readAll()).object();
    }();
    return data;
}

Appearance &appearance()
{
    static Appearance instance;
    return instance;
}

QString uiLanguage()
{
    return language;
}

void setUiLanguage(const QString &id)
{
    const auto old = language;
    language = catalog()["tr"].toObject().contains(id) ? id : "zh";
    static QPointer<StandardText> standard;
    auto *app = QCoreApplication::instance();
    if (!app)
        return;
    if (!standard) {
        standard = new StandardText(app);
        QCoreApplication::installTranslator(standard);
    } else if (language != old) {
        QEvent change(QEvent::LanguageChange);
        QCoreApplication::sendEvent(app, &change);
    }
}

QString trKey(const QString &key)
{
    return catalog()["tr"][language][key].toString(key);
}

QString tipHtml(const QString &text)
{
    const auto start = text.trimmed();
    if (start.isEmpty() || start.startsWith("<html", Qt::CaseInsensitive)
        || start.startsWith("<!doctype", Qt::CaseInsensitive))
        return text;
    return "<html><body>" + text.toHtmlEscaped().replace('\n', "<br>") + "</body></html>";
}

QString uiColor(const QString &key)
{
    return appearance().color(key);
}

bool isGlass()
{
    return appearance().glass();
}

QIcon actionIcon(const QString &name)
{
    return appearance().actionIcon(name);
}

QFont uiFont(int pt, bool bold)
{
#if defined(Q_OS_WIN)
    QFont font("Segoe UI", pt);
#elif defined(Q_OS_MACOS)
    QFont font("PingFang SC", pt);
#else
    QFont font("Noto Sans CJK SC", pt);
#endif
#ifndef Q_OS_WIN
    /* 独立工具窗口的旧样式和显式字体使用同一套系统替代字体。 */
    static const bool aliases = [family = font.family()] {
        for (const auto *name : {"Segoe UI", "Microsoft YaHei", "Microsoft YaHei UI", "SF Pro Display"})
            QFont::insertSubstitution(name, family);
        QFont::insertSubstitution("Consolas", monoFont(10).family());
#ifdef Q_OS_MACOS
        QFont::insertSubstitution("Segoe UI Symbol", "Apple Symbols");
#else
        QFont::insertSubstitution("Segoe UI Symbol", family);
#endif
        return true;
    }();
    Q_UNUSED(aliases)
#endif
    if (bold)
        font.setWeight(QFont::DemiBold);
    return font;
}

QFont monoFont(int pt)
{
#if defined(Q_OS_WIN)
    return QFont("Consolas", pt);
#elif defined(Q_OS_MACOS)
    return QFont("Menlo", pt);
#else
    return QFont("DejaVu Sans Mono", pt);
#endif
}

QString toolStyle(QString style)
{
#ifdef Q_OS_MACOS
    // Cocoa 在使用字体替换表之前就会查找缺失的字体，需在解析 QSS 前替换。
    style.replace("'Segoe UI'", "'" + uiFont(10).family() + "'");
    style.replace("'Consolas'", "'" + monoFont(10).family() + "'");
#endif
    return style;
}

/*
 * update_tools.h - 关于对话框、静默版本检查及已校验安装包下载。
 */
#pragma once
#include "app/updater.h"

class QCheckBox;
class QDialog;
class QLabel;
class QPushButton;
class QScrollArea;
class QSettings;

class UpdateTools final : public QObject {
    Q_OBJECT
public:
    /**
     * UpdateTools() - 初始化自动和手动两路独立检查
     * @parent: 持有本控制器及关于对话框的主窗
     * @settings: 主窗配置副本，保存自动检查开关
     */
    UpdateTools(QWidget *parent, QSettings &settings);

    /**
     * showDialog() - 显示可拖动的模态关于对话框
     */
    void showDialog();

    /**
     * refresh() - 同步当前主题和语言
     */
    void refresh();

    /**
     * stopAll() - 取消启动延迟、定期检查、手动请求和未完成的写入
     */
    void stopAll();

    /**
     * chooseInstaller() - 仅选择安装包的本地保存路径，不发起下载
     * @parent: 文件对话框的父窗口
     * @title: 已翻译的保存操作名称
     * @release: 当前平台的发布信息
     *
     * Context: GUI 线程，等待用户完成文件选择。
     * Return: 选择的文件路径，取消时为空。
     */
    static QString chooseInstaller(QWidget *parent, const QString &title, const Updates::Release &release);

    /**
     * startAutomatic() - 按配置启动五秒延迟和六小时定期检查
     */
    void startAutomatic();

    /**
     * launchPending() - 再次核对文件后打开已确认的安装包
     *
     * Context: 主窗口已完成未保存工程确认。同步读取本地文件。
     * Return: 无安装请求或已成功交给系统时为真。
     */
    bool launchPending();

    /**
     * matchesInstaller() - 核对已下载文件是否仍匹配当前平台的新版本
     * @path: 下载保存的本地文件路径
     * @release: 已通过下载器检查的清单项
     *
     * Context: 同步读取文件，不执行安装。
     * Return: 类型、平台、大小和 SHA-256 全部匹配时为真。
     */
    static bool matchesInstaller(const QString &path, const Updates::Release &release);

signals:
    /**
     * installationRequested() - 用户确认安装，请主窗口执行退出前检查
     */
    void installationRequested();

    /**
     * badge() - 提示主窗显示可点击的新版本徽标
     * @version: 可更新版本号
     */
    void badge(QString version);

    /**
     * notice() - 向主窗报告操作结果
     * @message: 本地化信息
     * @error: 错误时为真
     */
    void notice(QString message, bool error);

private:
    void build();
    void automatic(bool enabled, int delay);
    void status(const QString &text);
    void checked(const Updates::Release &release, const QString &error);
    void download();
    void reset();

    QSettings &settings_;
    Updates::Updater silent_, manual_;
    QTimer startup_, periodic_;
    Updates::Release release_;
    QString pendingInstaller_;
    bool checking_ = false, fallback_ = false;
    QDialog *dialog_ = nullptr;
    QLabel *name_, *version_, *description_, *message_;
    QScrollArea *scroll_;
    QPushButton *check_, *action_, *close_;
    QCheckBox *automatic_;
};

/*
 * toolbox.h - 协议工具箱的单实例非模态窗口。
 */
#pragma once
#include <QDialog>
#include <QHash>

class QTabWidget;
class QComboBox;
class QCheckBox;
class QLineEdit;
class QPushButton;

class Toolbox final : public QDialog {
    Q_OBJECT
public:
    /**
     * Toolbox() - 建立转换页和校验计算页
     * @parent: 接管此工具箱的主窗口
     */
    explicit Toolbox(QWidget *parent);

    /**
     * refresh() - 仅更新语言和配色，不改变输入
     */
    void refresh();

private:
    QLineEdit *edit(const QString &key, bool locked = false);
    QWidget *converter();
    QWidget *checksums();
    void sequence(const QString &key);
    void interpret();
    void number(const QString &key = {});
    void compute();
    bool eventFilter(QObject *object, QEvent *event) override;

    QTabWidget *tabs_;
    QPushButton *help_;
    QComboBox *order_, *width_, *crcWidth_, *crcOrder_;
    QCheckBox *signed_, *text_, *refIn_, *refOut_;
    QHash<QString, QLineEdit *> fields_;
    QByteArray bytes_;
    quint64 raw_ = 0;
};

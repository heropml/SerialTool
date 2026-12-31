/*
 * receive_tools.h - 接收区的关键字分组、查找、书签和选区操作。
 *
 * 所有操作在界面线程进行，依赖主窗口持有的会话、设置和控件。
 */
#pragma once

#include <QJsonArray>
#include <QPointer>
#include <QRegularExpression>
#include <QTextEdit>
#include <QTimer>

class QComboBox;
class QDialog;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSettings;
class QVBoxLayout;
class SessionStore;
class SideBar;

class ReceiveTools final : public QObject {
    Q_OBJECT
public:
    /**
     * ReceiveTools() - 连接接收区控制条并读取原版关键字配置
     * @sessions: 主窗口的会话管理器
     * @settings: 当前窗口的配置
     * @side: 侧栏，提供显示参数和保存、清空按钮
     * @output: 首个会话的接收视图
     * @receiveRow: 已构造的接收卡标题行
     * @parent: 持有以上对象的窗口
     */
    ReceiveTools(SessionStore &sessions, QSettings &settings, SideBar *side,
                 QTextEdit *output, QHBoxLayout *receiveRow, QWidget *parent);

    /**
     * sync() - 切换标签后绑定当前文档，刷新本会话的查找和书签
     */
    void sync();

    /**
     * setOutput() - 在同步文档前将查找和滚动操作绑定到当前标签
     * @view: 窗口持有的接收视图，须在销毁旧视图前完成切换
     *
     * Context: 界面线程。
     */
    void setOutput(QTextEdit *view);

    /**
     * refresh() - 更新查找栏、关键字编辑器和菜单的语言与配色
     */
    void refresh();

    /**
     * flushPending() - 导出配置、检查工程改动或保存前立即提交待写入的关键字规则
     *
     * Context: 界面线程，在切换配置或工程之前调用。
     */
    void flushPending();

    /**
     * reload() - 导入配置后重新读取规则、生效分组和过滤状态
     */
    void reload();

    /**
     * appended() - 批量写入结束后合并接收区重绘请求
     * @doc: 刚完成追加的会话文档，调用方持有
     * @from: 可能发生改变的最早 UTF-16 位置，截断时可传零
     */
    void appended(QTextDocument *doc, int from);

    /**
     * clearMarks() - 清空指定文档的书签，重建活动窗口的查找和选区
     * @doc: 清屏的会话文档，由对应视图持有
     */
    void clearMarks(QTextDocument *doc);

    /**
     * convertedSelection() - 换算选中内容，无剪贴板或文档副作用
     * @toHex: 为真时输出空格分隔的大写 HEX，否则输出解码文本
     * @error: 失败时接收提示文本，成功时清空
     *
     * Return: 选区按界面编码转换的结果，空选区、超限或编码失败返回空串。
     */
    QString convertedSelection(bool toHex, QString &error) const;

signals:
    /**
     * notice() - 请求主窗口显示短暂提示
     * @text: 已翻译的文本
     */
    void notice(const QString &text);

    /**
     * importSettings() - 由主窗口选择并导入配置
     */
    void importSettings();

    /**
     * exportSettings() - 由主窗口导出配置
     */
    void exportSettings();

private:
    /**
     * struct Rule - 当前启用的预编译关键字规则
     * @pattern: 作用于单个方向正文的表达式
     * @scope: both、rx 或 tx
     * @style: 叠加颜色，不覆盖底层字符的元数据
     * @hex: 转储模式只匹配字节列
     */
    struct Rule {
        QRegularExpression pattern;
        QString scope;
        QTextCharFormat style;
        bool hex;
    };

    void saveGroups();
    void fillGroups();
    void activate();
    void scan(int from);
    void paint();
    void editor();
    void fillList();
    void fillRules();
    void addRule(const QJsonObject &rule);
    void commitRules();
    void makeSearch();
    void openSearch();
    void closeSearch();
    void updateSearch(bool reset);
    void page(int direction);
    void navigate(int step);
    void goToMatch(bool focus = true);
    void moveControls();
    void bookmark(int delta);
    void contextMenu(const QPoint &pos);
    void convert(bool toHex);
    void checksum();
    bool eventFilter(QObject *object, QEvent *event) override;

    SessionStore &sessions_;
    QSettings &settings_;
    SideBar *side_;
    QPointer<QTextEdit> output_;
    QPointer<QWidget> viewport_;
    QWidget *window_;
    QPointer<QTextDocument> doc_;
    QComboBox *group_;
    QPushButton *filter_, *bottom_;
    QDialog *editor_ = nullptr;
    QListWidget *list_;
    QVBoxLayout *rows_;
    QPushButton *remove_;
    int active_ = -1, edit_ = 0, dirty_ = -1;
    QJsonArray groups_;
    QList<Rule> rules_;
    QList<QTextEdit::ExtraSelection> colors_;
    QHash<QTextDocument *, QList<QTextCursor>> marks_;
    QTextCursor clicked_;
    int mark_ = -1;
    QTimer change_, save_, debounce_, selection_;
    QPointer<QWidget> bar_;
    QComboBox *mode_;
    QLineEdit *term_;
    QPushButton *sensitive_;
    QLabel *count_, *check_ = nullptr, *separator_ = nullptr;
    QRegularExpression query_;
    QList<QTextCursor> matches_;
    QList<int> starts_{0};
    int current_ = 0, revision_ = -1, characters_ = 0;
    bool more_ = false;
    bool terminal_ = false;
};

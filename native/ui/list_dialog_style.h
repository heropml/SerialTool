/*
 * list_dialog_style.h - 关键字分组、多条发送及模板编辑器共用的控件样式。
 */
#pragma once
#include "ui/resources.h"

/**
 * listDialogStyle() - 按当前皮肤和界面语言生成列表编辑器样式
 *
 * Context: 应用主题初始化后的界面线程。
 * Return: 用于对话框的 Qt 样式表。
 */
inline QString listDialogStyle()
{
    return QString(
        "QDialog{background:%1;color:%2;}"
        "QDialog QLabel,QDialog QCheckBox{background:transparent;color:%2;font-size:12px;}"
        "QLabel#MsHint,QLabel#HintLabel{color:%3;font-size:11px;}"
        "QLabel#MsDragGrip{color:%3;font-size:13px;}"
        "QLabel#MsDragGrip:hover{color:%7;}"
        "QDialog QCheckBox{font-size:11px;spacing:4px;}"
        "QDialog QCheckBox::indicator{width:14px;height:14px;border-radius:3px;"
        "border:1px solid %5;background:%4;}"
        "QDialog QCheckBox::indicator:hover{border-color:%7;}"
        "QDialog QCheckBox::indicator:checked{background:%7;border-color:%7;}"
        "QDialog QCheckBox::indicator:indeterminate{background:%7;border:4px solid %4;}"
        "QDialog QPushButton{background:%4;color:%2;border:1px solid %5;border-radius:6px;"
        "font-size:12px;padding:5px 12px;}"
        "QDialog QPushButton:hover{background:%6;}"
        "QPushButton#PlotPrimaryBtn,QPushButton#MsSendBtn{background:%7;color:white;"
        "border:0px;padding:4px 12px;}"
        "QPushButton#PlotPrimaryBtn{padding:5px 16px;font-weight:500;}"
        "QPushButton#MsDelBtn{color:%3;padding:0px;border:none;background:transparent;"
        "font-size:13px;font-weight:bold;}"
        "QPushButton#MsDelBtn:hover{color:%10;}"
        "QPushButton#MsGhostBtn{background:%11;border:none;padding:5px 10px;border-radius:8px;}"
        "QPushButton#MsGhostBtn:hover{background:%6;}"
        "QPushButton#MsSendBtn:hover,QPushButton#PlotPrimaryBtn:hover{background:%12;}"
        "QDialog QPushButton:disabled{background:%4;color:%3;}"
        "QListWidget{background:%9;color:%2;border:1px solid %5;border-radius:8px;padding:4px;outline:0;}"
        "QListWidget::item{padding:5px 8px;border-radius:4px;}"
        "QListWidget::item:selected{background:%7;color:white;}"
        "QListWidget#KwGroupList{background:%4;padding:3px;font-size:12px;}"
        "QListWidget#KwGroupList::item{padding:5px 6px;border-radius:5px;}"
        "QListWidget#KwGroupList::item:hover{background:%6;}"
        "QListWidget#KwGroupList::item:selected{background:%7;color:white;}"
        "QListWidget#KwGroupList QLineEdit{background:%8;border:1px solid %7;padding:1px 4px;}"
        "QDialog QLineEdit,QPlainTextEdit#SnipBody{background:%4;color:%2;border:1px solid %5;"
        "border-radius:6px;selection-background-color:%7;}"
        "QDialog QLineEdit{font-family:'%13';font-size:12px;padding:4px 8px;}"
        "QLineEdit#SnipSearch,QLineEdit#SnipName{padding:5px 8px;}"
        "QDialog#SnippetsDialog QListWidget#SnipList{padding:0px;border-radius:6px;}"
        "QDialog#SendHistoryDialog QLineEdit#SnipSearch{padding:6px 10px;font-family:'%14';}"
        "QDialog QLineEdit:focus{border-color:%7;background:%8;}"
        "QScrollArea#MsScroll,QWidget#MsListHost{background:transparent;border:none;}"
        "QFrame#MsRow{background:%9;border-radius:8px;}"
        "QSplitter#MsNameSplit::handle{background:%5;margin:4px 1px;border-radius:2px;}"
        "QSplitter#MsNameSplit::handle:hover{background:%7;}")
        .arg(uiColor("window_bg"), uiColor("text"), uiColor("text_sec"), uiColor("input_bg"),
             uiColor("separator"), uiColor("ghost_hover"), uiColor("accent"),
             uiColor("input_focus_bg"), uiColor("card_bg"), uiColor("danger"),
             uiColor("ghost_bg"), uiColor("accent_hover"), monoFont(10).family(), uiFont(10).family());
}

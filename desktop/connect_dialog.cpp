#include "connect_dialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QVBoxLayout>

namespace monitor {

std::optional<Login> askLogin(QWidget* parent, const Profile& old, bool editing) {
    QDialog dialog(parent);
    dialog.setWindowTitle(editing ? "连接设置 · EmbWave" : "添加 SSH 设备 · EmbWave");
    dialog.setMinimumWidth(470);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(22,18,22,20);
    layout->setSpacing(13);
    auto* title = new QLabel("连接 Linux 设备");
    title->setObjectName("heading");
    layout->addWidget(title);
    auto* note = new QLabel("通过 SSH / SFTP 临时部署采集器。密码与密钥口令仅在本次会话中使用。");
    note->setObjectName("muted");
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* form = new QFormLayout;
    form->setVerticalSpacing(9);
    form->setHorizontalSpacing(18);
    layout->addLayout(form);
    auto input = [](const char* id, QString value, QString placeholder = {}) {
        auto* field = new QLineEdit(value);
        field->setObjectName(id);
        field->setPlaceholderText(placeholder);
        field->setMaxLength(512);
        return field;
    };
    auto* row = new QHBoxLayout;
    auto* host = input("hostEdit", old.host, "IP 地址或主机名");
    auto* port = new QSpinBox;
    port->setObjectName("portEdit");
    port->setRange(1,65535);
    port->setValue(old.port);
    port->setMinimumWidth(80);
    row->addWidget(host,1);
    row->addWidget(port);
    form->addRow("主机 / 端口", row);
    auto* alias = input("aliasEdit",old.alias,"可选，默认显示主机地址");
    alias->setMaxLength(32);
    form->addRow("设备名称",alias);
    auto* user = input("userEdit",old.user,"Linux 用户名");
    form->addRow("用户名",user);
    auto* method = new QComboBox;
    method->setObjectName("authMethod");
    method->addItems({"密码","SSH 私钥"});
    method->setCurrentIndex(old.privateKey.isEmpty() ? 0 : 1);
    form->addRow("身份验证",method);
    auto* keyRow = new QWidget;
    auto* file = new QHBoxLayout(keyRow);
    file->setContentsMargins(0,0,0,0);
    auto* key = input("keyEdit",old.privateKey,"本机私钥文件");
    auto* browse = new QPushButton("浏览…");
    browse->setAutoDefault(false);
    QObject::connect(browse,&QPushButton::clicked,&dialog,[&] {
        const auto path = QFileDialog::getOpenFileName(&dialog,"选择 SSH 私钥");
        if (!path.isEmpty()) key->setText(path);
    });
    file->addWidget(key,1);
    file->addWidget(browse);
    form->addRow("密钥文件",keyRow);
    auto* password = input("passwordEdit",{});
    password->setEchoMode(QLineEdit::Password);
    password->setMaxLength(4096);
    auto* secretLabel = new QLabel;
    form->addRow(secretLabel,password);
    auto updateMethod = [&] {
        const bool pk = method->currentIndex() == 1;
        form->setRowVisible(keyRow,pk);
        password->clear();
        secretLabel->setText(pk ? "密钥口令" : "密码");
        password->setPlaceholderText(pk ? "未加密时可留空" : "不保存到磁盘");
    };
    QObject::connect(method,&QComboBox::currentIndexChanged,&dialog,updateMethod);
    updateMethod();
    auto* nic = input("interfaceEdit",old.interfaceName,"自动选择，也可指定 eth0 等接口");
    form->addRow("监控网卡",nic);
    auto* interval = new QComboBox;
    interval->setObjectName("intervalEdit");
    for (int ms : samplePeriods) interval->addItem(intervalText(ms), ms);
    interval->setCurrentIndex(interval->findData(old.intervalMs));
    form->addRow("采样周期",interval);
    auto* remote = input("remoteDirEdit",old.remoteDir,"默认 /tmp");
    form->addRow("临时目录",remote);
    auto* reconnect = new QCheckBox("网络中断后自动重连");
    reconnect->setObjectName("autoReconnect");
    reconnect->setChecked(old.reconnect);
    form->addRow(QString(),reconnect);
    auto* error = new QLabel;
    error->setObjectName("demo");
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    auto* actions = new QHBoxLayout;
    auto* cancel = new QPushButton("取消");
    auto* submit = new QPushButton("连接设备");
    submit->setObjectName("connectDevice");
    submit->setDefault(true);
    actions->addStretch();
    actions->addWidget(cancel);
    actions->addWidget(submit);
    layout->addLayout(actions);
    QObject::connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
    Login value;
    QObject::connect(submit,&QPushButton::clicked,&dialog,[&] {
        auto& p = value.profile;
        p.host = host->text().trimmed();
        p.port = quint16(port->value());
        p.alias = alias->text().trimmed();
        p.user = user->text().trimmed();
        p.privateKey = method->currentIndex() ? key->text().trimmed() : QString();
        p.interfaceName = nic->text().trimmed();
        p.intervalMs = interval->currentData().toInt();
        p.remoteDir = remote->text().trimmed();
        p.reconnect = reconnect->isChecked();
        const auto reject = [&](QString reason) { error->setText(reason); error->show(); };
        if (p.host.isEmpty() || p.host.contains(QRegularExpression(R"([\s/@])")) || p.user.isEmpty())
            return reject("请分别填写主机地址和用户名。");
        if (method->currentIndex() && !QFileInfo(p.privateKey).isFile())
            return reject("请选择可读取的 SSH 私钥。");
        if (!method->currentIndex() && password->text().isEmpty())
            return reject("请输入密码。");
        value.secret = password->text().toUtf8();
        password->clear();
        dialog.accept();
    });
    if (editing) password->setFocus();
    else host->setFocus();
    if (dialog.exec() == QDialog::Accepted) return value;
    return std::nullopt;
}

bool trustHost(QWidget* parent, const Profile& p, const QString& fingerprint) {
    QMessageBox prompt(QMessageBox::Question, "首次连接 · 核对主机指纹", {},
                       QMessageBox::Yes | QMessageBox::No, parent);
    prompt.setObjectName("trustHost");
    prompt.setTextFormat(Qt::PlainText);
    prompt.setText("首次连接 " + p.endpoint() + "\n\n" + fingerprint +
                   "\n\n请与设备上的 SSH 主机指纹核对。确认一致后才会发送登录凭据。");
    prompt.button(QMessageBox::Yes)->setText("信任并连接");
    prompt.button(QMessageBox::No)->setText("取消");
    prompt.setDefaultButton(QMessageBox::No);
    return prompt.exec() == QMessageBox::Yes;
}

} // namespace monitor

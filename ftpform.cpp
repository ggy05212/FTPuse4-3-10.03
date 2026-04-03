#include "ftpform.h"
#include "ui_ftpform.h"
#include <QMessageBox>
#include <QDir>
#include <QProgressBar>
#include <QPushButton>
#include<QDebug>
#include<QTimer>
#include <QSettings>

ftpform::ftpform(QWidget *parent)
    : QWidget(parent)
    , ui(new Ui::ftpform)
{
    ui->setupUi(this);
    loadFtpConfig();
    initFtp();
    initTable();
}

ftpform::~ftpform()
{
    delete ui;
}

void ftpform::initFtp()
{
    ftp = new QFtp(this);
    connect(ftp, &QFtp::commandFinished, this, &ftpform::onCommandFinished);
    connect(ftp, &QFtp::listInfo, this, &ftpform::onListInfo);
    connect(ftp, &QFtp::dataTransferProgress, this, &ftpform::onProgress);

    m_keepAliveTimer = new QTimer(this);
    m_keepAliveTimer->setSingleShot(false);

    // ====================== 【修复心跳】永远发送，不受下载影响 ======================
    connect(m_keepAliveTimer, &QTimer::timeout, this, [this]() {
        qDebug() << "—— 定时器触发检查 —— 当前状态码:" << ftp->state();

        if (ftp->state() == QFtp::LoggedIn || ftp->state() == QFtp::Connected) {
            ftp->rawCommand("NOOP");
            qDebug() << "OK 已发送 NOOP";
        }
        else if (ftp->state() == QFtp::Unconnected) {
            // ====================== 【新增逻辑：自动重连】 ======================
            qDebug() << "Warning 连接已断开，尝试自动重连...";

            // 使用你配置文件里加载的参数重新连接
            ftp->connectToHost(m_ftpIP, m_ftpPort);
            ftp->login(m_ftpUser, m_ftpPwd);

            // 重连后，如果之前有没完成的下载任务，这里可以根据需要决定是否恢复
        }
        else {
            qDebug() << "Info 当前状态处于转换中，暂不处理。状态码:" << ftp->state();
        }
    });

    m_keepAliveTimer->start(5000);
}

void ftpform::initTable()
{
    ui->tableWidget->setColumnCount(6);
    ui->tableWidget->setHorizontalHeaderLabels({"序号", "名称", "日期", "大小", "操作", "进度"});
    ui->tableWidget->verticalHeader()->setVisible(false);

    ui->tableWidget->setColumnWidth(0, 60);
    ui->tableWidget->setColumnWidth(4, 110);
    ui->tableWidget->setColumnWidth(5, 160);

    ui->tableWidget->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    ui->tableWidget->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    ui->tableWidget->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);

    ui->tableWidget->setAlternatingRowColors(false);
    ui->tableWidget->setStyleSheet("QTableWidget::item { alignment: center; }");
}

void ftpform::on_FTPconnect_clicked()
{
    if (m_ftpIP.isEmpty()) {
        QMessageBox::warning(this, "提示", "配置文件中IP不能为空！");
        return;
    }

    // 【重登必须清空任务】
    m_taskList.clear();
    m_isDownloadingFolder = false;

    ftp->connectToHost(m_ftpIP, m_ftpPort);
    ftp->login(m_ftpUser, m_ftpPwd);
}

void ftpform::onCommandFinished(int id, bool error)
{
    // 1. 处理错误情况
    if (error) {
        qDebug() << "❌ FTP 错误：" << ftp->errorString();

        // 如果是心跳报错，通常意味着连接已断开
        if (ftp->currentCommand() == QFtp::RawCommand) {
             qDebug() << "⚠️ 心跳指令执行失败，连接可能已掉线";
        }

        // 【全局复位】
        m_isDownloadingFolder = false;
        m_taskList.clear();
        return;
    }

    // 2. 处理心跳响应 (NOOP)
    if (ftp->currentCommand() == QFtp::RawCommand) {
        // 当服务器执行完 NOOP 指令后会回调这里
        qDebug() << "ℹ️ [心跳反馈] 服务器已成功响应 NOOP 指令";
        return;
    }

    // 3. 处理登录成功
    if (ftp->currentCommand() == QFtp::Login) {
        QMessageBox::information(this, "成功", "登录成功！");
        ui->tableWidget->setRowCount(0);
        m_fileList.clear();
        ftp->list("/");
        return;
    }

    // 4. 处理列表获取成功
    if (ftp->currentCommand() == QFtp::List) {
        if (m_isDownloadingFolder) {
            processNextTask();
        }
        return;
    }

    // 5. 处理文件下载完成
    if (ftp->currentCommand() == QFtp::Get) {
        for (auto &item : m_fileList) {
            // 找到当前正在下载的那一行 UI
            if (item.btn && item.btn->text() == "下载中...") {
                if (item.file) {
                    item.file->close();
                    item.file->deleteLater();
                    item.file = nullptr;
                }
                item.btn->setText("已完成");
                item.btn->setStyleSheet("border:none; padding:5px 12px; background:#2E8B57; color:white; border-radius:3px;");
                break;
            }
        }
        // 继续执行队列里的下一个任务（文件夹递归下载时使用）
        processNextTask();
    }
}

void ftpform::onProgress(qint64 read, qint64 total)
{
    for (auto &item : m_fileList) {
        if (item.btn && item.btn->text() == "下载中...") {
            item.bar->setMaximum(static_cast<int>(total));
            item.bar->setValue(static_cast<int>(read));
            break;
        }
    }
}

// ==============================
// 递归下载（绝对稳定版）
// ==============================
void ftpform::startRecursiveScan(const QString &remoteDir, const QString &localDir)
{
    // 重连自动恢复
    if (ftp->state() == QFtp::Unconnected) {
        qDebug() << "FTP 自动重连中...";

        m_taskList.clear();
        m_isDownloadingFolder = false;

        ftp->connectToHost(m_ftpIP, m_ftpPort);
        ftp->login(m_ftpUser, m_ftpPwd);

        QTimer::singleShot(1200, this, [=]() {
            startRecursiveScan(remoteDir, localDir);
        });
        return;
    }

    m_isDownloadingFolder = true;
    m_currentRemoteDir = remoteDir;
    m_currentLocalDir = localDir;

    QDir().mkpath(localDir);
    ftp->cd(remoteDir);
    ftp->list();
}

// ==============================
// 下一个任务
// ==============================
void ftpform::processNextTask()
{
    if (m_taskList.isEmpty()) {
        m_isDownloadingFolder = false;
        qDebug() << "✅ 全部下载完成！";
        return;
    }

    DownloadTask task = m_taskList.first();
    m_taskList.pop_front();

    if (task.remotePath.endsWith("/")) {
        QDir().mkpath(task.localPath);
        m_currentRemoteDir = task.remotePath;
        m_currentLocalDir = task.localPath;
        ftp->cd(task.remotePath);
        ftp->list();
    } else {
        QFile *file = new QFile(task.localPath);
        if (!file->open(QIODevice::WriteOnly)) {
            file->deleteLater();
            processNextTask();
            return;
        }
        ftp->get(task.remotePath, file);
    }
}

void ftpform::loadFtpConfig()
{
    QSettings config("ftpconfig.ini", QSettings::IniFormat);
    config.setIniCodec("UTF-8");

    m_ftpIP   = config.value("FTP/IP",   "127.0.0.1").toString();
    m_ftpPort = config.value("FTP/Port", 21).toInt();
    m_ftpUser = config.value("FTP/User", "test").toString();
    m_ftpPwd  = config.value("FTP/Pwd",  "123456").toString();

    qDebug() << "加载FTP配置：" << m_ftpIP << m_ftpPort << m_ftpUser;
}

// ==============================
// 列表信息（过滤无效目录，根治 CWD 错误）
// ==============================
void ftpform::onListInfo(QUrlInfo info)
{
    // 过滤所有无效项
    if (info.name() == "." || info.name() == ".." || info.name().isEmpty())
        return;
    if (info.isDir() && (info.name().length() > 50 || info.name().contains("..")))
        return;

    if (m_isDownloadingFolder) {
        if (info.isDir()) {
            DownloadTask task;
            task.remotePath = m_currentRemoteDir + info.name() + "/";
            task.localPath = m_currentLocalDir + info.name() + "/";
            m_taskList.append(task);
        } else {
            DownloadTask task;
            task.remotePath = m_currentRemoteDir + info.name();
            task.localPath = m_currentLocalDir + info.name();
            m_taskList.append(task);
        }
        return;
    }

    // ---------- 界面显示 ----------
    int row = ui->tableWidget->rowCount();
    ui->tableWidget->insertRow(row);
    ui->tableWidget->setItem(row, 0, new QTableWidgetItem(QString::number(row + 1)));
    ui->tableWidget->item(row, 0)->setTextAlignment(Qt::AlignCenter);

    bool isDir = info.isDir();
    ui->tableWidget->setItem(row, 1, new QTableWidgetItem(isDir ? "📁 " + info.name() : info.name()));
    ui->tableWidget->item(row, 1)->setTextAlignment(Qt::AlignCenter);
    ui->tableWidget->setItem(row, 2, new QTableWidgetItem(info.lastModified().toString("yyyy-MM-dd HH:mm")));
    ui->tableWidget->item(row, 2)->setTextAlignment(Qt::AlignCenter);

    if (isDir) {
        ui->tableWidget->setItem(row, 3, new QTableWidgetItem("文件夹"));
        ui->tableWidget->item(row, 3)->setTextAlignment(Qt::AlignCenter);
    } else {
        qint64 s = info.size();
        QString sz;
        if (s >= 1024*1024*1024) sz = QString::number(s/(1024*1024*1024.0),'f',2)+" GB";
        else if (s >= 1024*1024) sz = QString::number(s/(1024*1024.0),'f',2)+" MB";
        else if (s >= 1024) sz = QString::number(s/1024.0,'f',2)+" KB";
        else sz = QString::number(s)+" B";
        ui->tableWidget->setItem(row, 3, new QTableWidgetItem(sz));
        ui->tableWidget->item(row, 3)->setTextAlignment(Qt::AlignCenter);
    }

    QWidget *btnWidget = new QWidget();
    QHBoxLayout *layout = new QHBoxLayout(btnWidget);
    layout->setContentsMargins(6, 3, 6, 3);
    QPushButton *btn = new QPushButton();
    btn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    layout->addWidget(btn);

    QWidget *barWidget = new QWidget();
    QHBoxLayout *barlayout = new QHBoxLayout(barWidget);
    barlayout->setContentsMargins(6,3,6,3);
    QProgressBar *bar = new QProgressBar();
    bar->setValue(0);
    barlayout->addWidget(bar);

    if (!isDir) {
        btn->setText("下载");
        btn->setStyleSheet(R"(
            QPushButton { border:none; padding:5px 12px; background:#409EFF; color:white; border-radius:3px; }
            QPushButton:hover { background:#3388EE; }
        )");
    } else {
        btn->setText("下载文件夹");
        btn->setStyleSheet("QPushButton{border:none;padding:5px 12px;background:#FF6666;color:white;border-radius:3px;}QPushButton:hover{background:#EE5555;}");
    }

    ui->tableWidget->setCellWidget(row, 4, btnWidget);
    ui->tableWidget->setCellWidget(row, 5, barWidget);

    FileItem item;
    item.name = info.name();
    item.isDir = isDir;
    item.btn = btn;
    item.bar = bar;
    item.file = nullptr;
    m_fileList.append(item);

    connect(btn, &QPushButton::clicked, this, [=]() {
        if (btn->text() == "已完成" || btn->text() == "下载中...")
            return;

        // 点击下载前复位所有状态（根治重登后路径错误）
        m_taskList.clear();
        m_isDownloadingFolder = false;

        btn->setText("下载中...");
        btn->setStyleSheet("border:none;padding:5px 12px;background:#FF9500;color:white;border-radius:3px;");

        if (!isDir) {
            QDir().mkpath("D:/FTP_DOWNLOAD/");
            QString path = "D:/FTP_DOWNLOAD/" + info.name();
            QFile *f = new QFile(path);
            if (f->open(QIODevice::WriteOnly)) {
                for (auto &i : m_fileList) {
                    if (i.name == info.name() && !i.isDir)
                        i.file = f;
                }
                ftp->get(info.name(), f);
            }
        } else {
            QString remote = "/" + info.name() + "/";
            QString local = "D:/FTP_DOWNLOAD/" + info.name() + "/";
            startRecursiveScan(remote, local);
        }
    });
}

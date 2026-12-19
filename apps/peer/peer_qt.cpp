#include "packet.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHeaderView>
#include <QHostAddress>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QNetworkInterface>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

namespace {

constexpr int maxInputBytes = static_cast<int>(Protocol::MAX_PAYLOAD);
const QRegularExpression readyLine(QStringLiteral(R"(^Peer (\d+) listening on UDP port (\d+)$)"));
const QRegularExpression chatLine(QStringLiteral(R"(^Peer (\d+): (.*)$)"));
const QRegularExpression tableHeader(QStringLiteral(R"(^(Active peers|Catalog) \((\d+)\)$)"));
const QRegularExpression peerLine(QStringLiteral(R"(^(\d+) (\S+)$)"));
const QRegularExpression fileLine(QStringLiteral(R"(^([0-9a-fA-F]{64}) (.+) size=(\d+) chunks=(\d+/\d+)$)"));

struct WireField {
    const char* name;
    std::size_t bytes;
    const char* purpose;
};

using PacketHeader = Protocol::PacketHeader;
constexpr WireField wireFields[] = {
    {"magic", sizeof(PacketHeader::magic), "Protocol marker 0x5032 (P2)."},
    {"version", sizeof(PacketHeader::version), "Wire format version. The current version is 1."},
    {"type", sizeof(PacketHeader::type), "Message kind, such as CHAT, HEARTBEAT, or CHUNK_DATA."},
    {"flags", sizeof(PacketHeader::flags), "Bits for reliable delivery, valid ACK data, and probes."},
    {"stream", sizeof(PacketHeader::stream), "0 for control and chat. 1 for bulk file data."},
    {"window", sizeof(PacketHeader::window), "Available receive slots when ACK data is valid."},
    {"sender_id", sizeof(PacketHeader::sender_id), "ID of the sending peer."},
    {"sender_session", sizeof(PacketHeader::sender_session), "Sender's session for this link."},
    {"receiver_session", sizeof(PacketHeader::receiver_session), "Receiver's session. A new JOIN uses zero."},
    {"seq", sizeof(PacketHeader::seq), "Sequence number for reliable delivery."},
    {"ack", sizeof(PacketHeader::ack), "Next reliable sequence the receiver expects."},
    {"sack", sizeof(PacketHeader::sack), "Bitmap for later packets already received."},
    {"payload_len", sizeof(PacketHeader::payload_len), "Bytes after the header."},
    {"reserved", sizeof(PacketHeader::reserved), "Reserved field. Sent as zero."},
    {"crc32", sizeof(PacketHeader::crc32), "Checksum over the header and payload."},
};

constexpr std::size_t wireHeaderBytes() {
    std::size_t total = 0;
    for (const auto& field : wireFields) total += field.bytes;
    return total;
}
static_assert(wireHeaderBytes() == Protocol::HEADER_SIZE);

QWidget* makeHeaderReference() {
    auto* reference = new QTabWidget;
    auto* layoutPage = new QWidget;
    auto* layout = new QVBoxLayout(layoutPage);
    auto* summary = new QLabel(QObject::tr("<b>%1-byte header</b> &nbsp;·&nbsp; Up to %2 payload bytes &nbsp;·&nbsp; %3 bytes per datagram")
                                   .arg(Protocol::HEADER_SIZE).arg(Protocol::MAX_PAYLOAD).arg(Protocol::MAX_DATAGRAM));
    summary->setWordWrap(true);
    layout->addWidget(summary);
    auto* table = new QTableWidget(static_cast<int>(sizeof(wireFields) / sizeof(wireFields[0])), 4);
    table->setAccessibleName(QObject::tr("Packet header fields and byte counts"));
    table->setHorizontalHeaderLabels({QObject::tr("Offset"), QObject::tr("Field"), QObject::tr("Bytes"), QObject::tr("Purpose")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table->verticalHeader()->hide();
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setAlternatingRowColors(true);
    std::size_t offset = 0;
    int row = 0;
    for (const auto& field : wireFields) {
        table->setItem(row, 0, new QTableWidgetItem(QString::number(offset)));
        table->setItem(row, 1, new QTableWidgetItem(QString::fromLatin1(field.name)));
        table->setItem(row, 2, new QTableWidgetItem(QString::number(field.bytes)));
        table->setItem(row, 3, new QTableWidgetItem(QString::fromLatin1(field.purpose)));
        offset += field.bytes;
        ++row;
    }
    layout->addWidget(table, 1);
    auto* calculator = new QHBoxLayout;
    auto* payload = new QSpinBox;
    payload->setAccessibleName(QObject::tr("Payload byte count"));
    payload->setRange(0, static_cast<int>(Protocol::MAX_PAYLOAD));
    payload->setValue(5);
    auto* total = new QLabel;
    const auto updateTotal = [total](int bytes) {
        total->setText(QObject::tr("%1 header + %2 payload = %3 bytes")
                           .arg(Protocol::HEADER_SIZE).arg(bytes).arg(Protocol::HEADER_SIZE + bytes));
    };
    QObject::connect(payload, &QSpinBox::valueChanged, total, updateTotal);
    updateTotal(payload->value());
    calculator->addWidget(new QLabel(QObject::tr("Payload bytes")));
    calculator->addWidget(payload);
    calculator->addWidget(total, 1);
    layout->addLayout(calculator);
    auto* note = new QLabel(QObject::tr("Offsets start at 0. Multi-byte numbers use network byte order. These sizes describe the encoded UDP payload, excluding the operating system's UDP and IP headers."));
    note->setWordWrap(true);
    layout->addWidget(note);
    reference->addTab(layoutPage, QObject::tr("Wire layout"));

    auto* functions = new QTextBrowser;
    functions->setAccessibleName(QObject::tr("C++ header functions and types"));
    functions->setHtml(QObject::tr(R"(
        <h3>packet.h · PacketHeader and Packet</h3>
        <p><code>encodePacket(packet, output, capacity, outputLength)</code> writes the header and payload to a byte buffer and computes the CRC.</p>
        <p><code>decodePacket(buffer, length, packet)</code> checks the datagram length, payload length, and CRC before returning the fields. <code>encodeResultText</code> and <code>decodeResultText</code> describe the result.</p>
        <h3>bytes.h · Integer encoding</h3>
        <p><code>writeU16</code>, <code>writeU32</code>, and <code>writeU64</code> write 2, 4, and 8 bytes in network order. <code>readU16</code>, <code>readU32</code>, and <code>readU64</code> turn those bytes back into integers.</p>
        <h3>transport.hpp · How the app sends and receives</h3>
        <p><code>local_id()</code> returns this peer's ID. <code>send()</code> queues reliable data. <code>send_unreliable()</code> sends packets such as heartbeats. <code>send_to_addr()</code> starts a JOIN to an address. <code>cancel_queued()</code> drops unsent messages on a link and stream. <code>set_callbacks()</code> connects the app to the message and link events.</p>
        <p><code>PeerId</code> is 4 bytes, while <code>StreamId</code> and <code>MessageType</code> are 1 byte each. <code>NetAddress</code> holds an IP string and a 2-byte port value in memory.</p>
        <h3>peer_directory.hpp · Active peers</h3>
        <p><code>find_peer(id)</code> looks up a peer. <code>active_peers()</code> returns a snapshot. The membership implementation also uses <code>upsert_peer</code>, <code>remove_peer</code>, <code>record_heartbeat</code>, and <code>expire_peers</code> to keep that list current.</p>
        <h3>chat/module.hpp · Group chat</h3>
        <p><code>send_chat()</code> gives one copy to the sender callback for each other peer. <code>receive_chat()</code> displays the incoming sender ID and message.</p>
        <p>The 48-byte wire header is written field by field. C++ structs can contain padding, and containers such as strings and vectors hold dynamic data.</p>
    )"));
    reference->addTab(functions, QObject::tr("Functions and types"));
    return reference;
}

class Workspace final : public QWidget {
public:
    Workspace() {
        setWindowTitle(tr("Peer Workspace"));
        resize(1100, 720);
        setMinimumSize(485, 470);
        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(22, 18, 22, 18);
        root->setSpacing(14);
        auto* header = new QHBoxLayout;
        auto* appTitle = new QLabel(tr("Peer Workspace"));
        appTitle->setObjectName(QStringLiteral("title"));
        auto* guide = new QPushButton(tr("Quick Guide"));
        guide->setToolTip(tr("Learn how to start, join, chat, and share files (F1)"));
        connect(guide, &QPushButton::clicked, this, [this] { showGuide(); });
        auto* helpShortcut = new QShortcut(QKeySequence(Qt::Key_F1), this);
        connect(helpShortcut, &QShortcut::activated, this, [this] { showGuide(); });
        status_->setObjectName(QStringLiteral("status"));
        header->addWidget(appTitle);
        header->addStretch();
        header->addWidget(guide);
        header->addWidget(status_);
        root->addLayout(header);

        body_ = new QSplitter(Qt::Horizontal);
        body_->setChildrenCollapsible(false);
        auto* sidebar = new QScrollArea;
        sidebar->setWidgetResizable(true);
        sidebar->setFrameShape(QFrame::NoFrame);
        sidebar->setMinimumWidth(235);
        sidebar->setMinimumHeight(125);
        auto* side = new QFrame;
        side->setObjectName(QStringLiteral("sidebar"));
        sidebar->setWidget(side);
        auto* connection = new QVBoxLayout(side);
        connection->setContentsMargins(14, 14, 14, 14);
        connection->setSpacing(9);
        connection->addWidget(heading(tr("Connection")));
        bootstrap_->setPlaceholderText(tr("Join address, e.g. 192.168.1.25:4100"));
        bootstrap_->setAccessibleName(tr("Join address"));
        connection->addWidget(bootstrap_);
        auto* connectionHint = new QLabel(tr("Leave blank to host. Paste a join address to connect to another peer."));
        connectionHint->setWordWrap(true);
        connection->addWidget(connectionHint);
        auto* advanced = new QPushButton(tr("Advanced settings"));
        advanced->setCheckable(true);
        connection->addWidget(advanced);
        auto* options = new QWidget;
        auto* fields = new QFormLayout(options);
        fields->setContentsMargins(0, 0, 0, 0);
        port_->setPlaceholderText(tr("Automatic"));
        port_->setValidator(new QIntValidator(0, 65535, port_));
        folder_->setPlaceholderText(tr("Automatic"));
        fields->addRow(tr("UDP port"), port_);
        auto* folderRow = new QHBoxLayout;
        folderRow->addWidget(folder_);
        folderRow->addWidget(browse_);
        fields->addRow(tr("Data folder"), folderRow);
        connection->addWidget(options);
        options->hide();
        connect(advanced, &QPushButton::toggled, options, &QWidget::setVisible);
        connect(browse_, &QPushButton::clicked, this, [this] {
            const QString path = QFileDialog::getExistingDirectory(this, tr("Choose a peer data folder"), folder_->text());
            if (!path.isEmpty()) folder_->setText(path);
        });
        auto* buttons = new QHBoxLayout;
        start_->setObjectName(QStringLiteral("primary"));
        buttons->addWidget(start_);
        buttons->addWidget(leave_);
        connection->addLayout(buttons);
        invite_->setTitle(tr("Your join address"));
        auto* inviteLayout = new QHBoxLayout(invite_);
        auto* copy = new QPushButton(tr("Copy"));
        inviteLayout->addWidget(addresses_, 1);
        inviteLayout->addWidget(copy);
        copy->setToolTip(tr("Copy this peer’s address so another peer can join"));
        connection->addWidget(invite_);
        connection->addWidget(heading(tr("Online peers")));
        connection->addWidget(peers_, 1);
        body_->addWidget(sidebar);
        connect(copy, &QPushButton::clicked, this, [this] {
            const QString endpoint = addresses_->currentData().toString();
            if (endpoint.isEmpty()) return;
            QApplication::clipboard()->setText(endpoint);
            notice_->setText(tr("Copied %1. Paste it into the other peer’s Join address.").arg(endpoint));
        });

        auto* tabs = new QTabWidget;
        auto* chat = new QWidget;
        auto* chatLayout = new QVBoxLayout(chat);
        chatLayout->addWidget(heading(tr("Group chat")));
        chatLayout->addWidget(chatLog_, 1);
        auto* composer = new QHBoxLayout;
        message_->setPlaceholderText(tr("Write a message…"));
        message_->setAccessibleName(tr("Message"));
        send_->setObjectName(QStringLiteral("primary"));
        composer->addWidget(message_, 1);
        composer->addWidget(send_);
        chatLayout->addLayout(composer);
        tabs->addTab(chat, tr("Chat"));

        auto* files = new QWidget;
        auto* fileLayout = new QVBoxLayout(files);
        fileLayout->addWidget(heading(tr("Shared files")));
        auto* fileButtons = new QHBoxLayout;
        share_->setObjectName(QStringLiteral("primary"));
        for (auto* button : {share_, download_, refresh_}) fileButtons->addWidget(button);
        fileButtons->addStretch();
        fileLayout->addLayout(fileButtons);
        files_->setHorizontalHeaderLabels({tr("File name"), tr("Bytes"), tr("Chunks")});
        files_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        files_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        files_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        files_->verticalHeader()->hide();
        files_->setSelectionBehavior(QAbstractItemView::SelectRows);
        files_->setSelectionMode(QAbstractItemView::SingleSelection);
        files_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        fileLayout->addWidget(files_, 1);
        downloadLocation_->setWordWrap(true);
        downloadLocation_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        downloadLocation_->setTextFormat(Qt::PlainText);
        fileLayout->addWidget(downloadLocation_);
        tabs->addTab(files, tr("Files"));
        tabs->addTab(activity_, tr("Activity"));
        tabs->addTab(makeHeaderReference(), tr("Header Reference"));
        tabs->setUsesScrollButtons(true);
        tabs->setMinimumHeight(210);
        body_->addWidget(tabs);
        body_->setStretchFactor(0, 0);
        body_->setStretchFactor(1, 1);
        body_->setSizes({300, 800});
        root->addWidget(body_, 1);
        notice_->setWordWrap(true);
        notice_->setTextFormat(Qt::PlainText);
        root->addWidget(notice_);

        for (auto* log : {chatLog_, activity_}) {
            log->setReadOnly(true);
            log->setMaximumBlockCount(300);
        }
        process_.setProcessChannelMode(QProcess::MergedChannels);
        connect(&process_, &QProcess::started, this, [this] {
            if (leaving_) sendLine(QStringLiteral("/leave"));
        });
        connect(&process_, &QProcess::readyReadStandardOutput, this, [this] { readOutput(); });
        connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) reset(tr("Could not start the peer: %1").arg(process_.errorString()));
        });
        connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus exit) {
            readOutput();
            reset(exit == QProcess::NormalExit && code == 0 ? tr("Left the group.") : tr("Peer stopped. See Activity for details."));
            if (closing_) close();
        });
        leaveTimer_.setSingleShot(true);
        leaveTimer_.setInterval(3000);
        connect(&leaveTimer_, &QTimer::timeout, this, [this] {
            if (process_.state() != QProcess::NotRunning) process_.kill();
        });
        timer_.setInterval(2300);
        connect(&timer_, &QTimer::timeout, this, [this] { refresh(); });
        connect(start_, &QPushButton::clicked, this, [this] { startPeer(); });
        connect(leave_, &QPushButton::clicked, this, [this] { leave(); });
        connect(refresh_, &QPushButton::clicked, this, [this] { refresh(); });
        connect(send_, &QPushButton::clicked, this, [this] { sendChat(); });
        connect(message_, &QLineEdit::returnPressed, this, [this] { sendChat(); });
        connect(files_, &QTableWidget::itemSelectionChanged, this, [this] { updateControls(); });
        connect(download_, &QPushButton::clicked, this, [this] {
            if (auto* item = files_->item(files_->currentRow(), 0)) sendLine(QStringLiteral("/get ") + item->data(Qt::UserRole).toString());
        });
        connect(share_, &QPushButton::clicked, this, [this] {
            const QString file = QFileDialog::getOpenFileName(this, tr("Choose a file to share"));
            if (!file.isEmpty()) sendLine(QStringLiteral("/share ") + file);
        });
        updateControls();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        if (!body_ || body_->count() < 2) return;
        const bool compact = event->size().width() < 840;
        const auto orientation = compact ? Qt::Vertical : Qt::Horizontal;
        if (body_->orientation() == orientation) return;
        body_->setOrientation(orientation);
        body_->setSizes(compact ? QList<int>{190, 490} : QList<int>{285, 755});
    }

    void closeEvent(QCloseEvent* event) override {
        if (process_.state() == QProcess::NotRunning) {
            event->accept();
            return;
        }
        closing_ = true;
        leave();
        event->ignore();
    }

private:
    enum class Table { None, Peers, Files };

    void showGuide() {
        QDialog guide(this);
        guide.setWindowTitle(tr("Peer Workspace Quick Guide"));
        guide.resize(610, 480);
        auto* layout = new QVBoxLayout(&guide);
        layout->addWidget(heading(tr("Get started with Peer Workspace")));
        auto* instructions = new QTextBrowser;
        instructions->setAccessibleName(tr("Quick Guide instructions"));
        instructions->setHtml(tr(R"(
            <h3>1. Start or join a group</h3>
            <p>To <b>start a group</b>, leave <b>Join address</b> blank and click <b>Start peer</b>.
            The app picks a free UDP port and a data folder automatically.</p>
            <p>To <b>join a group</b>, have the host select their Wi-Fi address under <b>Your join address</b>
            and click <b>Copy</b>. Paste the address into <b>Join address</b> and click <b>Start peer</b>.
            For two windows on one computer, the host can select <b>This computer only</b>.</p>
            <h3>2. Chat</h3>
            <p>Wait for the other person to appear under <b>Online peers</b>. Open <b>Chat</b>, type a message,
            and press Enter or click <b>Send</b>.</p>
            <h3>3. Share or download a file</h3>
            <p>In <b>Files</b>, click <b>Share file</b> to pick a file. To receive a file, select its row and click
            <b>Download selected</b>. <b>Activity</b> shows the result and the saved path.</p>
            <h3>4. Leave or troubleshoot</h3>
            <p>Click <b>Leave</b> to disconnect. If no peers appear, check the host is online, both devices
            are on the same Wi-Fi, and its firewall allows the host's UDP port.
            Use <b>Advanced settings</b> to set a fixed port or choose a data folder.</p>
            <p>Open <b>Header Reference</b> to revise the packet layout, byte counts and related C++ functions.</p>
        )"));
        layout->addWidget(instructions, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
        connect(buttons, &QDialogButtonBox::rejected, &guide, &QDialog::reject);
        layout->addWidget(buttons);
        guide.exec();
    }

    static QLabel* heading(const QString& text) {
        auto* label = new QLabel(text);
        label->setObjectName(QStringLiteral("heading"));
        return label;
    }

    void updateControls() {
        const bool idle = process_.state() == QProcess::NotRunning;
        start_->setEnabled(idle);
        browse_->setEnabled(idle);
        for (auto* field : {bootstrap_, port_, folder_}) field->setEnabled(idle);
        for (auto* button : {send_, share_, refresh_}) button->setEnabled(online_);
        message_->setEnabled(online_);
        leave_->setEnabled(!idle && !leaving_);
        invite_->setVisible(online_);
        download_->setEnabled(online_ && !files_->selectedItems().isEmpty());
    }

    void startPeer() {
        if (process_.state() != QProcess::NotRunning) return;
        const auto bootstrap = bootstrap_->text().trimmed();
        static const QRegularExpression endpoint(QStringLiteral(R"(^([0-9.]+):([0-9]{1,5})$)"));
        if (!bootstrap.isEmpty()) {
            const auto match = endpoint.match(bootstrap);
            const QHostAddress ip(match.captured(1));
            const auto number = match.captured(2).toUInt();
            if (!match.hasMatch() || ip.protocol() != QAbstractSocket::IPv4Protocol ||
                ip == QHostAddress::AnyIPv4 || ip == QHostAddress::Broadcast || ip.isMulticast() || number == 0 || number > 65535) {
                notice_->setText(tr("Enter an IPv4 join address and UDP port, for example 192.168.1.25:4100."));
                return;
            }
        }
        const QString executable = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("peer"));
        if (!QFileInfo(executable).isExecutable()) {
            notice_->setText(tr("Build the peer target alongside peer_qt."));
            return;
        }
        const QString folder = folder_->text().isEmpty() ? automaticFolder_ : QDir(folder_->text()).absolutePath();
        downloadLocation_->setText(tr("Downloads: %1").arg(QDir(folder).filePath(QStringLiteral("downloads"))));
        QStringList args{QStringLiteral("--port"), port_->text().isEmpty() ? QStringLiteral("0") : port_->text(),
                         QStringLiteral("--data-dir"), folder};
        if (!bootstrap.isEmpty()) args << QStringLiteral("--bootstrap") << bootstrap;
        pending_.clear();
        rows_.clear();
        table_ = Table::None;
        chatLog_->clear();
        activity_->clear();
        status_->setText(tr("Starting…"));
        notice_->setText(tr("Opening the UDP socket…"));
        process_.start(executable, args);
        updateControls();
    }

    bool sendLine(const QString& line) {
        const QByteArray bytes = line.toUtf8();
        if (bytes.size() > maxInputBytes || bytes.contains('\n') || bytes.contains('\r') || bytes.contains('\0')) {
            notice_->setText(tr("Enter one line of at most %1 UTF-8 bytes.").arg(maxInputBytes));
            return false;
        }
        if (process_.state() != QProcess::Running || process_.write(bytes + '\n') < 0) return false;
        return true;
    }

    void sendChat() {
        const QString text = message_->text();
        if (text.startsWith(QLatin1Char('/'))) {
            notice_->setText(tr("Use the workspace controls to run peer commands."));
            return;
        }
        if (!text.trimmed().isEmpty() && online_ && sendLine(text)) {
            chatLog_->appendPlainText(tr("You  ·  %1").arg(text));
            message_->clear();
        }
    }

    void refresh() {
        if (!online_) return;
        sendLine(QStringLiteral("/peers"));
        sendLine(QStringLiteral("/files"));
    }

    void leave() {
        if (leaving_) return;
        leaving_ = true;
        online_ = false;
        timer_.stop();
        status_->setText(tr("Leaving…"));
        updateControls();
        sendLine(QStringLiteral("/leave"));
        leaveTimer_.start();
    }

    void reset(const QString& notice) {
        timer_.stop();
        leaveTimer_.stop();
        online_ = leaving_ = false;
        status_->setText(tr("Offline"));
        peers_->clear();
        files_->setRowCount(0);
        notice_->setText(notice);
        updateControls();
    }

    void readOutput() {
        pending_ += process_.readAllStandardOutput();
        qsizetype newline;
        while ((newline = pending_.indexOf('\n')) >= 0) {
            QByteArray line = pending_.left(newline);
            pending_.remove(0, newline + 1);
            if (line.endsWith('\r')) line.chop(1);
            consume(QString::fromUtf8(line));
        }
    }

    void consume(const QString& line) {
        if (const auto ready = readyLine.match(line); ready.hasMatch() && !leaving_) {
            online_ = true;
            status_->setText(tr("Online  ·  UDP %1").arg(ready.captured(2)));
            showAddresses(ready.captured(2));
            notice_->setText(tr("Copy your join address to another peer on the same network."));
            updateControls();
            refresh();
            timer_.start();
        } else if (const auto chat = chatLine.match(line); chat.hasMatch()) {
            chatLog_->appendPlainText(tr("Peer %1  ·  %2").arg(chat.captured(1), chat.captured(2)));
            return;
        } else if (const auto header = tableHeader.match(line); header.hasMatch()) {
            table_ = header.captured(1) == QStringLiteral("Active peers") ? Table::Peers : Table::Files;
            expected_ = header.captured(2).toInt();
            rows_.clear();
            if (expected_ == 0) showTable();
            return;
        } else if (table_ != Table::None) {
            const auto row = (table_ == Table::Peers ? peerLine : fileLine).match(line);
            if (row.hasMatch()) {
                rows_.append(row.capturedTexts().mid(1));
                if (rows_.size() == expected_) showTable();
                return;
            }
        }
        activity_->appendPlainText(line);
        if (line.startsWith(QStringLiteral("Shared ")) || line.startsWith(QStringLiteral("Share failed")) ||
            line.startsWith(QStringLiteral("Download")) || line.startsWith(QStringLiteral("Cannot ")) ||
            line.startsWith(QStringLiteral("No ")) || line.startsWith(QStringLiteral("Could not"))) notice_->setText(line);
    }

    void showAddresses(const QString& port) {
        addresses_->clear();
        for (const auto& iface : QNetworkInterface::allInterfaces()) {
            if (!iface.flags().testFlag(QNetworkInterface::IsUp) || iface.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
            for (const auto& item : iface.addressEntries()) {
                if (item.ip().protocol() != QAbstractSocket::IPv4Protocol) continue;
                const QString endpoint = item.ip().toString() + QLatin1Char(':') + port;
                const QString label = tr("%1 · %2").arg(endpoint, iface.humanReadableName());
                if (iface.type() == QNetworkInterface::Wifi) addresses_->insertItem(0, label, endpoint);
                else addresses_->addItem(label, endpoint);
            }
        }
        addresses_->addItem(tr("This computer only"), QStringLiteral("127.0.0.1:") + port);
        addresses_->setCurrentIndex(0);
    }

    void showTable() {
        if (table_ == Table::Peers) {
            peers_->clear();
            for (const auto& row : rows_) peers_->addItem(tr("Peer %1\n%2").arg(row[0], row[1]));
        } else {
            const auto* selected = files_->item(files_->currentRow(), 0);
            const QString current = selected ? selected->data(Qt::UserRole).toString() : QString();
            const QSignalBlocker blocker(files_);
            files_->setRowCount(rows_.size());
            int restore = -1;
            for (int i = 0; i < rows_.size(); ++i) {
                const auto& row = rows_[i];
                auto* name = new QTableWidgetItem(row[1]);
                name->setData(Qt::UserRole, row[0]);
                files_->setItem(i, 0, name);
                files_->setItem(i, 1, new QTableWidgetItem(row[2]));
                files_->setItem(i, 2, new QTableWidgetItem(row[3]));
                if (row[0] == current) restore = i;
            }
            if (restore >= 0) files_->selectRow(restore);
            else files_->clearSelection();
        }
        table_ = Table::None;
        updateControls();
    }

    const QString automaticFolder_ = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .filePath(QStringLiteral("peer-") + QUuid::createUuid().toString(QUuid::WithoutBraces));
    QProcess process_;
    QTimer timer_;
    QTimer leaveTimer_;
    QByteArray pending_;
    Table table_ = Table::None;
    QList<QStringList> rows_;
    int expected_ = 0;
    bool online_ = false, leaving_ = false, closing_ = false;
    QSplitter* body_ = nullptr;
    QLineEdit *bootstrap_ = new QLineEdit, *port_ = new QLineEdit, *folder_ = new QLineEdit, *message_ = new QLineEdit;
    QPushButton *start_ = new QPushButton(tr("Start peer")), *leave_ = new QPushButton(tr("Leave")),
                *send_ = new QPushButton(tr("Send")), *share_ = new QPushButton(tr("Share file")),
                *download_ = new QPushButton(tr("Download selected")), *refresh_ = new QPushButton(tr("Refresh")),
                *browse_ = new QPushButton(tr("Browse"));
    QLabel *status_ = new QLabel(tr("Offline")), *notice_ = new QLabel(tr("Start a peer or enter a join address."));
    QLabel* downloadLocation_ = new QLabel;
    QGroupBox* invite_ = new QGroupBox;
    QComboBox* addresses_ = new QComboBox;
    QListWidget* peers_ = new QListWidget;
    QTableWidget* files_ = new QTableWidget(0, 3);
    QPlainTextEdit *chatLog_ = new QPlainTextEdit, *activity_ = new QPlainTextEdit;
};

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("CNPeer"));
    app.setApplicationName(QStringLiteral("Peer Workspace"));
    app.setStyle(QStringLiteral("Fusion"));
    const int regularFont = QFontDatabase::addApplicationFont(QStringLiteral(":/peer-fonts/Lato-Regular.ttf"));
    QFontDatabase::addApplicationFont(QStringLiteral(":/peer-fonts/Lato-Bold.ttf"));
    if (regularFont >= 0) {
        QFont font = app.font();
        font.setFamily(QStringLiteral("Lato"));
        app.setFont(font);
    }
    app.setStyleSheet(QStringLiteral(R"(
        QWidget { background: #f3f7fd; color: #17324e; font-size: 14px; }
        QLabel#title { color: #124596; font-size: 28px; font-weight: 700; }
        QLabel#heading { color: #124596; font-size: 18px; font-weight: 700; }
        QLabel#status { color: #164f98; padding: 6px 12px; background: #e4efff; border-radius: 12px; }
        QFrame#sidebar, QTabWidget::pane { border: 1px solid #c8daf0; border-radius: 10px; }
        QFrame#sidebar, QFrame#sidebar QLabel { background: #ffffff; }
        QSplitter::handle { background: #ddeafb; width: 6px; height: 6px; }
        QLineEdit, QPlainTextEdit, QTextBrowser, QListWidget, QTableWidget, QComboBox, QSpinBox { background: #ffffff; border: 1px solid #b8cce5; border-radius: 7px; padding: 6px; selection-background-color: #dbeaff; selection-color: #17324e; }
        QTableWidget { alternate-background-color: #eff6ff; }
        QLineEdit:focus { border-color: #2563c5; }
        QPushButton { background: #edf4ff; color: #184d92; border: 1px solid #b8cce5; border-radius: 7px; padding: 8px 12px; }
        QPushButton:hover { background: #e0edff; }
        QPushButton#primary { background: #1d58b5; color: #ffffff; font-weight: 700; }
        QPushButton#primary:hover { background: #174897; }
        QPushButton:disabled, QPushButton#primary:disabled { background: #e7eef8; color: #6b7f98; }
        QTabBar::tab, QHeaderView::section { background: #eaf2fd; padding: 8px 12px; border: 1px solid #c8daf0; }
        QTabBar::tab:selected { color: #174f9f; background: #ffffff; border-bottom: 2px solid #2563c5; }
        QGroupBox { border: 1px solid #b8cce5; border-radius: 7px; margin-top: 12px; padding-top: 6px; }
        QGroupBox::title { subcontrol-origin: margin; left: 6px; padding: 0 4px; }
    )"));
    Workspace window;
    window.show();
    return app.exec();
}

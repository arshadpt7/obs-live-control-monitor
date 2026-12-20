#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QFrame>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QDateTime>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLineEdit>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QRegularExpression>
#include <QList>
#include <QHash>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif
#include <thread>
#include <string>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

// UI pointers
static QLabel *g_obsStatusLabel = nullptr;
static QLabel *g_platformStatusLabel = nullptr;
static QLabel *g_lastUpdatedLabel = nullptr;
static QTableWidget *g_destinationsTable = nullptr;
static QPlainTextEdit *g_linksInput = nullptr;
static QLineEdit *g_apiKeyInput = nullptr;
static QLabel *g_pollStatusLabel = nullptr;

// Monitoring state
static QTimer *g_pollTimer = nullptr;
static QString g_obsMainStatus = "OFFLINE";
static QString g_obsMainColor = "#aaaaaa";

struct YouTubeDestination {
	QString originalUrl;
	QString videoId;
};
static QList<YouTubeDestination> g_ytDestinations;

static QString extract_youtube_video_id(const QString &url)
{
	const QString trimmed = url.trimmed();
	if (trimmed.isEmpty())
		return {};

	static const QRegularExpression re(
		R"((?:youtube\.com/(?:watch\?.*v=|live/|embed/)|youtu\.be/)([A-Za-z0-9_-]{11}))");
	QRegularExpressionMatch match = re.match(trimmed);
	if (match.hasMatch())
		return match.captured(1);

	static const QRegularExpression rawIdRe(R"(^[A-Za-z0-9_-]{11}$)");
	if (rawIdRe.match(trimmed).hasMatch())
		return trimmed;

	return {};
}

static bool winhttp_get(const QString &host, const QString &path, QByteArray &outBody, QString &outError)
{
#ifdef _WIN32
	std::wstring wHost = host.toStdWString();
	std::wstring wPath = path.toStdWString();

	HINTERNET hSession = WinHttpOpen(L"OBSLiveControlMonitor/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
	                                 WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!hSession) {
		outError = "WinHttpOpen failed";
		return false;
	}

	HINTERNET hConnect = WinHttpConnect(hSession, wHost.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
	if (!hConnect) {
		WinHttpCloseHandle(hSession);
		outError = "WinHttpConnect failed";
		return false;
	}

	HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", wPath.c_str(), nullptr, WINHTTP_NO_REFERER,
	                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
	if (!hRequest) {
		WinHttpCloseHandle(hConnect);
		WinHttpCloseHandle(hSession);
		outError = "WinHttpOpenRequest failed";
		return false;
	}

	BOOL ok = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
	if (ok)
		ok = WinHttpReceiveResponse(hRequest, nullptr);

	if (!ok) {
		outError = QString("HTTPS request failed (error %1)").arg(GetLastError());
		WinHttpCloseHandle(hRequest);
		WinHttpCloseHandle(hConnect);
		WinHttpCloseHandle(hSession);
		return false;
	}

	outBody.clear();
	DWORD bytesAvailable = 0;
	do {
		if (!WinHttpQueryDataAvailable(hRequest, &bytesAvailable) || bytesAvailable == 0)
			break;
		QByteArray chunk(bytesAvailable, '\0');
		DWORD bytesRead = 0;
		if (WinHttpReadData(hRequest, chunk.data(), bytesAvailable, &bytesRead) && bytesRead > 0) {
			outBody.append(chunk.constData(), bytesRead);
		}
	} while (bytesAvailable > 0);

	WinHttpCloseHandle(hRequest);
	WinHttpCloseHandle(hConnect);
	WinHttpCloseHandle(hSession);
	return true;
#else
	Q_UNUSED(host);
	Q_UNUSED(path);
	Q_UNUSED(outBody);
	outError = "WinHTTP is only available on Windows";
	return false;
#endif
}

static void update_overview_ui(const QString &obsStatus, const QString &obsColor,
                               const QString &platformStatus, const QString &platformColor)
{
	const QString timestamp = QDateTime::currentDateTime().toString("hh:mm:ss");

	if (g_obsStatusLabel) {
		g_obsStatusLabel->setText("OBS Output Status: " + obsStatus);
		g_obsStatusLabel->setStyleSheet(QString("font-weight: bold; color: %1;").arg(obsColor));
	}

	if (g_platformStatusLabel) {
		g_platformStatusLabel->setText("Platform Broadcast Status: " + platformStatus);
		g_platformStatusLabel->setStyleSheet(QString("font-weight: bold; color: %1;").arg(platformColor));
	}

	if (g_lastUpdatedLabel) {
		g_lastUpdatedLabel->setText("Last updated: " + timestamp);
	}
}

static void set_row_status(int row, const QString &title, const QString &obsStatus, const QString &obsColor,
                           const QString &platStatus, const QString &platColor)
{
	if (!g_destinationsTable || row < 0 || row >= g_destinationsTable->rowCount())
		return;

	if (!title.isEmpty())
		g_destinationsTable->item(row, 1)->setText(title);

	auto *obsItem = g_destinationsTable->item(row, 2);
	auto *platItem = g_destinationsTable->item(row, 3);
	auto *timeItem = g_destinationsTable->item(row, 4);

	obsItem->setText(obsStatus);
	obsItem->setForeground(QColor(obsColor));
	platItem->setText(platStatus);
	platItem->setForeground(QColor(platColor));
	timeItem->setText(QDateTime::currentDateTime().toString("hh:mm:ss"));
}

static void poll_youtube_destinations()
{
	if (g_ytDestinations.isEmpty())
		return;

	const QString apiKey = g_apiKeyInput ? g_apiKeyInput->text().trimmed() : "";
	if (apiKey.isEmpty()) {
		if (g_pollStatusLabel) {
			g_pollStatusLabel->setText("Status: Paste your YouTube Data API v3 key in the Settings tab.");
			g_pollStatusLabel->setStyleSheet("color: #f39c12;");
		}
		for (int i = 0; i < g_ytDestinations.size(); ++i) {
			set_row_status(i + 1, QString(), g_obsMainStatus, g_obsMainColor, "API KEY MISSING", "#f39c12");
		}
		return;
	}

	QStringList ids;
	for (const auto &dest : g_ytDestinations) {
		ids << dest.videoId;
	}
	const QList<YouTubeDestination> destCopy = g_ytDestinations;
	const QString path = QString("/youtube/v3/videos?part=snippet,liveStreamingDetails&id=%1&key=%2")
	                             .arg(ids.join(','), apiKey);

	std::thread([path, destCopy]() {
		QByteArray body;
		QString err;
		const bool ok = winhttp_get("www.googleapis.com", path, body, err);

		if (!g_destinationsTable)
			return;

		QMetaObject::invokeMethod(
			g_destinationsTable,
			[ok, body, err, destCopy]() {
				if (!ok) {
					if (g_pollStatusLabel) {
						g_pollStatusLabel->setText("API Error: " + err);
						g_pollStatusLabel->setStyleSheet("color: #e74c3c;");
					}
					for (int i = 0; i < destCopy.size(); ++i) {
						set_row_status(i + 1, QString(), g_obsMainStatus, g_obsMainColor,
						               "API UNAVAILABLE", "#e74c3c");
					}
					return;
				}

				const QJsonDocument doc = QJsonDocument::fromJson(body);
				const QJsonArray items = doc.object().value("items").toArray();

				if (doc.object().contains("error")) {
					const QString apiMsg = doc.object().value("error").toObject().value("message").toString("API error");
					if (g_pollStatusLabel) {
						g_pollStatusLabel->setText("YouTube API: " + apiMsg);
						g_pollStatusLabel->setStyleSheet("color: #e74c3c;");
					}
					for (int i = 0; i < destCopy.size(); ++i) {
						set_row_status(i + 1, QString(), g_obsMainStatus, g_obsMainColor,
						               "API ERROR", "#e74c3c");
					}
					return;
				}

				QHash<QString, QJsonObject> byId;
				for (const auto &val : items) {
					const QJsonObject obj = val.toObject();
					byId.insert(obj.value("id").toString(), obj);
				}

				int liveCount = 0;
				for (int i = 0; i < destCopy.size(); ++i) {
					const auto &dest = destCopy[i];
					if (!byId.contains(dest.videoId)) {
						set_row_status(i + 1, "ID: " + dest.videoId, g_obsMainStatus, g_obsMainColor,
						               "NOT FOUND / PRIVATE", "#e74c3c");
						continue;
					}

					const QJsonObject obj = byId.value(dest.videoId);
					const QJsonObject snippet = obj.value("snippet").toObject();
					const QJsonObject liveDetails = obj.value("liveStreamingDetails").toObject();

					const QString title = snippet.value("title").toString("YouTube Stream");
					const QString liveContent = snippet.value("liveBroadcastContent").toString();
					const bool hasEnded = liveDetails.contains("actualEndTime");

					if (liveContent == "live") {
						liveCount++;
						set_row_status(i + 1, title, g_obsMainStatus, g_obsMainColor,
						               "LIVE CONFIRMED", "#2ecc71");
					} else if (liveContent == "upcoming") {
						set_row_status(i + 1, title, g_obsMainStatus, g_obsMainColor,
						               "UPCOMING / STARTING", "#f39c12");
					} else if (hasEnded || liveContent == "none") {
						set_row_status(i + 1, title, g_obsMainStatus, g_obsMainColor,
						               "BROADCAST ENDED", "#e74c3c");
					} else {
						set_row_status(i + 1, title, g_obsMainStatus, g_obsMainColor,
						               "UNKNOWN", "#f39c12");
					}
				}

				if (g_pollStatusLabel) {
					g_pollStatusLabel->setText(
						QString("Last checked %1 — %2/%3 live confirmed")
							.arg(QDateTime::currentDateTime().toString("hh:mm:ss"))
							.arg(liveCount)
							.arg(destCopy.size()));
					g_pollStatusLabel->setStyleSheet(liveCount > 0 ? "color: #2ecc71;" : "color: #f39c12;");
				}

				update_overview_ui(
					g_obsMainStatus, g_obsMainColor,
					QString("%1 / %2 YouTube live confirmed").arg(liveCount).arg(destCopy.size()),
					liveCount > 0 ? "#2ecc71" : "#f39c12");
			},
			Qt::QueuedConnection);
	}).detach();
}

static void rebuild_destinations_from_input()
{
	if (!g_linksInput || !g_destinationsTable)
		return;

	g_ytDestinations.clear();
	const QStringList lines = g_linksInput->toPlainText().split('\n', Qt::SkipEmptyParts);
	for (const QString &line : lines) {
		const QString id = extract_youtube_video_id(line);
		if (!id.isEmpty()) {
			g_ytDestinations.append({line.trimmed(), id});
		}
	}

	g_destinationsTable->setRowCount(1 + g_ytDestinations.size());

	g_destinationsTable->setItem(0, 0, new QTableWidgetItem("OBS Main"));
	g_destinationsTable->setItem(0, 1, new QTableWidgetItem("Primary Output"));
	g_destinationsTable->setItem(0, 2, new QTableWidgetItem(g_obsMainStatus));
	g_destinationsTable->setItem(0, 3, new QTableWidgetItem("N/A"));
	g_destinationsTable->setItem(0, 4, new QTableWidgetItem("--:--:--"));

	for (int i = 0; i < g_ytDestinations.size(); ++i) {
		const int row = i + 1;
		g_destinationsTable->setItem(row, 0, new QTableWidgetItem("YouTube"));
		g_destinationsTable->setItem(row, 1, new QTableWidgetItem("ID: " + g_ytDestinations[i].videoId));
		g_destinationsTable->setItem(row, 2, new QTableWidgetItem(g_obsMainStatus));
		g_destinationsTable->setItem(row, 3, new QTableWidgetItem("CHECKING..."));
		g_destinationsTable->setItem(row, 4, new QTableWidgetItem("--:--:--"));
	}

	poll_youtube_destinations();
}

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
		g_obsMainStatus = "STARTING";
		g_obsMainColor = "#f39c12";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		g_obsMainStatus = "OBS CONNECTED";
		g_obsMainColor = "#2ecc71";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		g_obsMainStatus = "STOPPING";
		g_obsMainColor = "#f39c12";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		g_obsMainStatus = "OFFLINE";
		g_obsMainColor = "#aaaaaa";
		break;
	default:
		return;
	}

	if (g_obsStatusLabel) {
		QMetaObject::invokeMethod(
			g_obsStatusLabel,
			[]() {
				update_overview_ui(g_obsMainStatus, g_obsMainColor, "UNKNOWN (Checking...)", "#f39c12");
				set_row_status(0, QString(), g_obsMainStatus, g_obsMainColor, "N/A", "#aaaaaa");
			},
			Qt::QueuedConnection);
	}
}

static QWidget *create_monitor_dock(QWidget *parent)
{
	auto *root = new QWidget(parent);
	auto *rootLayout = new QVBoxLayout(root);
	rootLayout->setContentsMargins(6, 6, 6, 6);

	g_pollTimer = new QTimer(root);
	g_pollTimer->setInterval(15000);
	QObject::connect(g_pollTimer, &QTimer::timeout, []() { poll_youtube_destinations(); });
	g_pollTimer->start();

	auto *tabs = new QTabWidget(root);

	// 1. Overview Tab
	auto *overviewTab = new QWidget(tabs);
	auto *ovLayout = new QVBoxLayout(overviewTab);
	ovLayout->setContentsMargins(10, 10, 10, 10);
	ovLayout->setSpacing(8);

	auto *title = new QLabel("OBS Live Control Monitor", overviewTab);
	title->setStyleSheet("font-size: 15px; font-weight: bold;");

	auto *card = new QFrame(overviewTab);
	card->setFrameShape(QFrame::StyledPanel);
	auto *cardLayout = new QVBoxLayout(card);

	g_obsStatusLabel = new QLabel("OBS Output Status: OFFLINE", card);
	g_obsStatusLabel->setStyleSheet("font-weight: bold; color: #aaaaaa;");

	g_platformStatusLabel = new QLabel("Platform Broadcast Status: OFFLINE", card);
	g_platformStatusLabel->setStyleSheet("font-weight: bold; color: #aaaaaa;");

	g_lastUpdatedLabel = new QLabel("Last updated: --:--:--", card);
	g_lastUpdatedLabel->setStyleSheet("color: #888888; font-size: 11px;");

	cardLayout->addWidget(g_obsStatusLabel);
	cardLayout->addWidget(g_platformStatusLabel);
	cardLayout->addWidget(g_lastUpdatedLabel);

	ovLayout->addWidget(title);
	ovLayout->addWidget(card);
	ovLayout->addWidget(new QLabel("Audio Monitor: Pending Phase 5", overviewTab));
	ovLayout->addWidget(new QLabel("Video Monitor: Pending Phase 6", overviewTab));
	ovLayout->addStretch();
	tabs->addTab(overviewTab, "Overview");

	// 2. Destinations Tab
	auto *destTab = new QWidget(tabs);
	auto *destLayout = new QVBoxLayout(destTab);
	destLayout->setContentsMargins(6, 6, 6, 6);

	destLayout->addWidget(new QLabel("Paste YouTube Live links (one per line, 4-8 supported):", destTab));
	g_linksInput = new QPlainTextEdit(destTab);
	g_linksInput->setPlaceholderText("https://www.youtube.com/watch?v=...\nhttps://youtube.com/live/...");
	g_linksInput->setMaximumHeight(90);
	destLayout->addWidget(g_linksInput);

	auto *btnRow = new QHBoxLayout();
	auto *monitorBtn = new QPushButton("Monitor Links", destTab);
	auto *checkNowBtn = new QPushButton("Check Now", destTab);
	btnRow->addWidget(monitorBtn);
	btnRow->addWidget(checkNowBtn);
	btnRow->addStretch();
	destLayout->addLayout(btnRow);

	g_pollStatusLabel = new QLabel("Status: Waiting for YouTube links...", destTab);
	g_pollStatusLabel->setStyleSheet("color: #aaaaaa; font-size: 11px;");
	destLayout->addWidget(g_pollStatusLabel);

	g_destinationsTable = new QTableWidget(1, 5, destTab);
	g_destinationsTable->setHorizontalHeaderLabels(
		{"Platform", "Destination", "OBS Output", "Platform Status", "Last Check"});
	g_destinationsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	g_destinationsTable->verticalHeader()->setVisible(false);
	g_destinationsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);

	g_destinationsTable->setItem(0, 0, new QTableWidgetItem("OBS Main"));
	g_destinationsTable->setItem(0, 1, new QTableWidgetItem("Primary Output"));
	g_destinationsTable->setItem(0, 2, new QTableWidgetItem("OFFLINE"));
	g_destinationsTable->setItem(0, 3, new QTableWidgetItem("N/A"));
	g_destinationsTable->setItem(0, 4, new QTableWidgetItem("--:--:--"));

	destLayout->addWidget(g_destinationsTable);

	QObject::connect(monitorBtn, &QPushButton::clicked, []() { rebuild_destinations_from_input(); });
	QObject::connect(checkNowBtn, &QPushButton::clicked, []() { poll_youtube_destinations(); });

	tabs->addTab(destTab, "Destinations");

	// 3. Audio Monitor Tab
	auto *audioTab = new QWidget(tabs);
	auto *audioLayout = new QVBoxLayout(audioTab);
	audioLayout->addWidget(new QLabel("Speech-oriented Audio Monitor (Phase 5)", audioTab));
	audioLayout->addStretch();
	tabs->addTab(audioTab, "Audio");

	// 4. Video Monitor Tab
	auto *videoTab = new QWidget(tabs);
	auto *videoLayout = new QVBoxLayout(videoTab);
	videoLayout->addWidget(new QLabel("Programme Video Monitor (Phase 6)", videoTab));
	videoLayout->addStretch();
	tabs->addTab(videoTab, "Video");

	// 5. History Tab
	auto *historyTab = new QWidget(tabs);
	auto *historyLayout = new QVBoxLayout(historyTab);
	historyLayout->addWidget(new QLabel("Persistent SQLite History & Logs (Phase 7)", historyTab));
	historyLayout->addStretch();
	tabs->addTab(historyTab, "History");

	// 6. Settings Tab
	auto *settingsTab = new QWidget(tabs);
	auto *settingsLayout = new QVBoxLayout(settingsTab);
	settingsLayout->setContentsMargins(10, 10, 10, 10);
	settingsLayout->addWidget(new QLabel("YouTube Data API v3 Key (single key for all public/unlisted links):", settingsTab));

	g_apiKeyInput = new QLineEdit(settingsTab);
	g_apiKeyInput->setEchoMode(QLineEdit::Password);
	g_apiKeyInput->setPlaceholderText("Paste your AIza... API key here");
	settingsLayout->addWidget(g_apiKeyInput);

	settingsLayout->addWidget(new QLabel("Note: Your key is kept hidden on screen. Do not share or commit it to GitHub.", settingsTab));
	settingsLayout->addStretch();
	tabs->addTab(settingsTab, "Settings");

	rootLayout->addWidget(tabs);
	return root;
}

bool obs_module_load(void)
{
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);

	QWidget *dockWidget = create_monitor_dock(nullptr);
	obs_frontend_add_dock_by_id("obs_live_control_monitor", "OBS Live Control Monitor", dockWidget);
	obs_frontend_add_event_callback(on_frontend_event, nullptr);

	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
	if (g_pollTimer) {
		g_pollTimer->stop();
		g_pollTimer = nullptr;
	}
	g_obsStatusLabel = nullptr;
	g_platformStatusLabel = nullptr;
	g_lastUpdatedLabel = nullptr;
	g_destinationsTable = nullptr;
	g_linksInput = nullptr;
	g_apiKeyInput = nullptr;
	g_pollStatusLabel = nullptr;
	obs_log(LOG_INFO, "plugin unloaded");
}

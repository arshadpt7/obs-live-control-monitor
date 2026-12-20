#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>
#include <util/platform.h>

#include <QWidget>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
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
#include <QSettings>

#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#endif
#include <thread>
#include <string>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

// UI pointers - Status
static QLabel *g_obsStatusLabel = nullptr;
static QLabel *g_platformStatusLabel = nullptr;
static QLabel *g_lastUpdatedLabel = nullptr;

// UI pointers - OBS Stats (Overview Tab)
static QLabel *g_cpuLabel = nullptr;
static QLabel *g_memLabel = nullptr;
static QLabel *g_diskFreeLabel = nullptr;
static QLabel *g_diskFullInLabel = nullptr;
static QLabel *g_fpsLabel = nullptr;
static QLabel *g_renderTimeLabel = nullptr;
static QLabel *g_renderLagLabel = nullptr;
static QLabel *g_encodeLagLabel = nullptr;
static QLabel *g_droppedFramesLabel = nullptr;
static QLabel *g_totalDataLabel = nullptr;
static QLabel *g_bitrateLabel = nullptr;

// UI pointers - Destinations & Settings
static QTableWidget *g_destinationsTable = nullptr;
static QPlainTextEdit *g_linksInput = nullptr;
static QLineEdit *g_apiKeyInput = nullptr;
static QLabel *g_keyStatusLabel = nullptr;
static QLabel *g_pollStatusLabel = nullptr;

// Timers & state
static QTimer *g_pollTimer = nullptr;
static QTimer *g_statsTimer = nullptr;
static os_cpu_usage_info_t *g_cpuUsageInfo = nullptr;
static uint64_t g_lastStreamBytes = 0;
static uint64_t g_lastRecordBytes = 0;
static qint64 g_lastStatsTimeMs = 0;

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

static QString format_bytes(uint64_t bytes)
{
	const double kb = 1024.0;
	const double mb = kb * 1024.0;
	const double gb = mb * 1024.0;
	if (bytes >= gb)
		return QString::number(bytes / gb, 'f', 2) + " GB";
	if (bytes >= mb)
		return QString::number(bytes / mb, 'f', 1) + " MB";
	return QString::number(bytes / kb, 'f', 0) + " KB";
}

static QString format_duration_minutes(double seconds)
{
	if (seconds <= 0.0)
		return "N/A";
	const qint64 totalSec = static_cast<qint64>(seconds);
	const qint64 hours = totalSec / 3600;
	const qint64 mins = (totalSec % 3600) / 60;
	if (hours > 99)
		return ">99 hrs";
	return QString("%1h %2m").arg(hours).arg(mins, 2, 10, QChar('0'));
}

static void update_obs_stats()
{
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	const double elapsedSec = (g_lastStatsTimeMs > 0) ? (nowMs - g_lastStatsTimeMs) / 1000.0 : 1.0;
	g_lastStatsTimeMs = nowMs;

	// 1. CPU & Memory
	if (g_cpuUsageInfo && g_cpuLabel) {
		const double cpu = os_cpu_usage_info_query(g_cpuUsageInfo);
		g_cpuLabel->setText(QString("%1%").arg(cpu, 0, 'f', 1));
	}
	if (g_memLabel) {
		const double memMb = os_get_proc_resident_size() / (1024.0 * 1024.0);
		g_memLabel->setText(QString("%1 MB").arg(memMb, 0, 'f', 1));
	}

	// 2. FPS & Render time
	if (g_fpsLabel) {
		const double fps = obs_get_active_fps();
		g_fpsLabel->setText(QString("%1").arg(fps, 0, 'f', 2));
	}
	if (g_renderTimeLabel) {
		const double avgMs = static_cast<double>(obs_get_average_frame_time_ns()) / 1000000.0;
		g_renderTimeLabel->setText(QString("%1 ms").arg(avgMs, 0, 'f', 1));
	}

	// 3. Rendering lag & Encoding lag
	if (g_renderLagLabel) {
		const uint32_t lagged = obs_get_lagged_frames();
		const uint32_t total = obs_get_total_frames();
		const double pct = (total > 0) ? (static_cast<double>(lagged) * 100.0 / total) : 0.0;
		g_renderLagLabel->setText(QString("%1 / %2 (%3%)").arg(lagged).arg(total).arg(pct, 0, 'f', 1));
		g_renderLagLabel->setStyleSheet(pct > 1.0 ? "color: #e74c3c; font-weight: bold;" : "");
	}
	if (g_encodeLagLabel) {
		video_t *video = obs_get_video();
		const uint32_t skipped = video ? video_output_get_skipped_frames(video) : 0;
		const uint32_t totalEnc = video ? video_output_get_total_frames(video) : 0;
		const double pct = (totalEnc > 0) ? (static_cast<double>(skipped) * 100.0 / totalEnc) : 0.0;
		g_encodeLagLabel->setText(QString("%1 / %2 (%3%)").arg(skipped).arg(totalEnc).arg(pct, 0, 'f', 1));
		g_encodeLagLabel->setStyleSheet(pct > 1.0 ? "color: #e74c3c; font-weight: bold;" : "");
	}

	// 4. Disk Space & Disk full in (approx.)
	const uint64_t freeBytes = os_get_free_disk_space("C:\\");
	if (g_diskFreeLabel) {
		g_diskFreeLabel->setText(format_bytes(freeBytes));
	}
	if (g_diskFullInLabel) {
		obs_output_t *recOut = obs_frontend_get_recording_output();
		if (recOut && obs_output_active(recOut)) {
			const uint64_t recBytes = obs_output_get_total_bytes(recOut);
			const double bytesPerSec = (recBytes >= g_lastRecordBytes && elapsedSec > 0.0)
			                                   ? (recBytes - g_lastRecordBytes) / elapsedSec
			                                   : 0.0;
			g_lastRecordBytes = recBytes;
			if (bytesPerSec > 1024.0) {
				g_diskFullInLabel->setText(format_duration_minutes(freeBytes / bytesPerSec));
			} else {
				g_diskFullInLabel->setText("Calculating...");
			}
		} else {
			g_lastRecordBytes = 0;
			g_diskFullInLabel->setText("Not recording");
		}
		if (recOut)
			obs_output_release(recOut);
	}

	// 5. Main Stream Output Stats
	obs_output_t *streamOut = obs_frontend_get_streaming_output();
	if (streamOut && obs_output_active(streamOut)) {
		const int dropped = obs_output_get_frames_dropped(streamOut);
		const int totalFrames = obs_output_get_total_frames(streamOut);
		const uint64_t totalBytes = obs_output_get_total_bytes(streamOut);
		const double kbps = (totalBytes >= g_lastStreamBytes && elapsedSec > 0.0)
		                            ? ((totalBytes - g_lastStreamBytes) * 8.0 / 1000.0) / elapsedSec
		                            : 0.0;
		g_lastStreamBytes = totalBytes;

		if (g_droppedFramesLabel) {
			const double pct = (totalFrames > 0) ? (static_cast<double>(dropped) * 100.0 / totalFrames) : 0.0;
			g_droppedFramesLabel->setText(QString("%1 / %2 (%3%)").arg(dropped).arg(totalFrames).arg(pct, 0, 'f', 1));
			g_droppedFramesLabel->setStyleSheet(pct > 1.0 ? "color: #e74c3c; font-weight: bold;" : "");
		}
		if (g_totalDataLabel)
			g_totalDataLabel->setText(format_bytes(totalBytes));
		if (g_bitrateLabel)
			g_bitrateLabel->setText(QString("%1 kb/s").arg(kbps, 0, 'f', 0));
	} else {
		g_lastStreamBytes = 0;
		if (g_droppedFramesLabel) {
			g_droppedFramesLabel->setText("0 / 0 (0.0%)");
			g_droppedFramesLabel->setStyleSheet("");
		}
		if (g_totalDataLabel)
			g_totalDataLabel->setText("0.0 MB");
		if (g_bitrateLabel)
			g_bitrateLabel->setText("0 kb/s");
	}
	if (streamOut)
		obs_output_release(streamOut);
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
					const QString apiMsg =
						doc.object().value("error").toObject().value("message").toString("API error");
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

static void save_plugin_settings()
{
	QSettings settings(QSettings::IniFormat, QSettings::UserScope, "OBSLiveControlMonitor", "plugin");
	if (g_apiKeyInput) {
		settings.setValue("youtube_api_key", g_apiKeyInput->text().trimmed());
	}
	if (g_linksInput) {
		settings.setValue("youtube_links", g_linksInput->toPlainText());
	}
	settings.sync();
}

static void load_plugin_settings()
{
	QSettings settings(QSettings::IniFormat, QSettings::UserScope, "OBSLiveControlMonitor", "plugin");
	if (g_apiKeyInput) {
		g_apiKeyInput->setText(settings.value("youtube_api_key", "").toString());
	}
	if (g_linksInput) {
		g_linksInput->setPlainText(settings.value("youtube_links", "").toString());
	}
}

static QWidget *create_monitor_dock(QWidget *parent)
{
	auto *root = new QWidget(parent);
	auto *rootLayout = new QVBoxLayout(root);
	rootLayout->setContentsMargins(6, 6, 6, 6);

	g_cpuUsageInfo = os_cpu_usage_info_start();

	g_pollTimer = new QTimer(root);
	g_pollTimer->setInterval(15000);
	QObject::connect(g_pollTimer, &QTimer::timeout, []() { poll_youtube_destinations(); });
	g_pollTimer->start();

	g_statsTimer = new QTimer(root);
	g_statsTimer->setInterval(1000);
	QObject::connect(g_statsTimer, &QTimer::timeout, []() { update_obs_stats(); });
	g_statsTimer->start();

	auto *tabs = new QTabWidget(root);

	// 1. Overview Tab
	auto *overviewTab = new QWidget(tabs);
	auto *ovLayout = new QVBoxLayout(overviewTab);
	ovLayout->setContentsMargins(8, 8, 8, 8);
	ovLayout->setSpacing(8);

	auto *statusCard = new QFrame(overviewTab);
	statusCard->setFrameShape(QFrame::StyledPanel);
	auto *statusLayout = new QVBoxLayout(statusCard);
	statusLayout->setSpacing(4);

	g_obsStatusLabel = new QLabel("OBS Output Status: OFFLINE", statusCard);
	g_obsStatusLabel->setStyleSheet("font-weight: bold; color: #aaaaaa;");
	g_platformStatusLabel = new QLabel("Platform Broadcast Status: OFFLINE", statusCard);
	g_platformStatusLabel->setStyleSheet("font-weight: bold; color: #aaaaaa;");
	g_lastUpdatedLabel = new QLabel("Last updated: --:--:--", statusCard);
	g_lastUpdatedLabel->setStyleSheet("color: #888888; font-size: 11px;");

	statusLayout->addWidget(g_obsStatusLabel);
	statusLayout->addWidget(g_platformStatusLabel);
	statusLayout->addWidget(g_lastUpdatedLabel);
	ovLayout->addWidget(statusCard);

	// OBS System & Performance Stats card
	auto *statsCard = new QFrame(overviewTab);
	statsCard->setFrameShape(QFrame::StyledPanel);
	auto *grid = new QGridLayout(statsCard);
	grid->setHorizontalSpacing(14);
	grid->setVerticalSpacing(4);

	auto addRow = [grid, statsCard](int r, const QString &labelText, QLabel *&valueLabel, const QString &initial) {
		grid->addWidget(new QLabel(labelText, statsCard), r, 0);
		valueLabel = new QLabel(initial, statsCard);
		valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		grid->addWidget(valueLabel, r, 1);
	};

	addRow(0, "CPU Usage:", g_cpuLabel, "0.0%");
	addRow(1, "Memory Usage:", g_memLabel, "0.0 MB");
	addRow(2, "Disk space available (C:):", g_diskFreeLabel, "--");
	addRow(3, "Disk full in (approx.):", g_diskFullInLabel, "Not recording");
	addRow(4, "FPS:", g_fpsLabel, "0.00");
	addRow(5, "Avg time to render frame:", g_renderTimeLabel, "0.0 ms");
	addRow(6, "Frames missed (rendering lag):", g_renderLagLabel, "0 / 0 (0.0%)");
	addRow(7, "Skipped frames (encoding lag):", g_encodeLagLabel, "0 / 0 (0.0%)");
	ovLayout->addWidget(statsCard);

	// Main Stream Output card
	auto *streamCard = new QFrame(overviewTab);
	streamCard->setFrameShape(QFrame::StyledPanel);
	auto *sGrid = new QGridLayout(streamCard);
	sGrid->setHorizontalSpacing(14);
	sGrid->setVerticalSpacing(4);

	auto addStreamRow = [sGrid, streamCard](int r, const QString &labelText, QLabel *&valueLabel, const QString &initial) {
		sGrid->addWidget(new QLabel(labelText, streamCard), r, 0);
		valueLabel = new QLabel(initial, streamCard);
		valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		sGrid->addWidget(valueLabel, r, 1);
	};

	addStreamRow(0, "Dropped Frames (Network):", g_droppedFramesLabel, "0 / 0 (0.0%)");
	addStreamRow(1, "Total Data:", g_totalDataLabel, "0.0 MB");
	addStreamRow(2, "Output Bitrate:", g_bitrateLabel, "0 kb/s");
	ovLayout->addWidget(streamCard);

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

	QObject::connect(monitorBtn, &QPushButton::clicked, []() {
		save_plugin_settings();
		rebuild_destinations_from_input();
	});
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
	settingsLayout->addWidget(
		new QLabel("YouTube Data API v3 Key (single key for all public/unlisted links):", settingsTab));

	g_apiKeyInput = new QLineEdit(settingsTab);
	g_apiKeyInput->setEchoMode(QLineEdit::Password);
	g_apiKeyInput->setPlaceholderText("Paste your AIza... API key here");
	settingsLayout->addWidget(g_apiKeyInput);

	auto *keyBtnRow = new QHBoxLayout();
	auto *saveKeyBtn = new QPushButton("Save Key", settingsTab);
	g_keyStatusLabel = new QLabel("", settingsTab);
	g_keyStatusLabel->setStyleSheet("color: #2ecc71; font-size: 11px;");
	keyBtnRow->addWidget(saveKeyBtn);
	keyBtnRow->addWidget(g_keyStatusLabel);
	keyBtnRow->addStretch();
	settingsLayout->addLayout(keyBtnRow);

	settingsLayout->addWidget(
		new QLabel("Note: Your key is kept hidden on screen. Do not share or commit it to GitHub.", settingsTab));
	settingsLayout->addStretch();
	tabs->addTab(settingsTab, "Settings");

	// Load saved settings BEFORE connecting auto-save
	load_plugin_settings();
	if (g_apiKeyInput && !g_apiKeyInput->text().trimmed().isEmpty() && g_keyStatusLabel) {
		g_keyStatusLabel->setText("Key loaded from disk.");
	}

	QObject::connect(g_apiKeyInput, &QLineEdit::textChanged, []() {
		save_plugin_settings();
		if (g_keyStatusLabel) {
			g_keyStatusLabel->setText("Auto-saved!");
			g_keyStatusLabel->setStyleSheet("color: #2ecc71; font-size: 11px;");
		}
	});
	QObject::connect(saveKeyBtn, &QPushButton::clicked, []() {
		save_plugin_settings();
		if (g_keyStatusLabel) {
			g_keyStatusLabel->setText("Saved to disk!");
			g_keyStatusLabel->setStyleSheet("color: #2ecc71; font-size: 11px;");
		}
	});

	if (!g_linksInput->toPlainText().trimmed().isEmpty()) {
		rebuild_destinations_from_input();
	}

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
	save_plugin_settings();
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
	if (g_pollTimer) {
		g_pollTimer->stop();
		g_pollTimer = nullptr;
	}
	if (g_statsTimer) {
		g_statsTimer->stop();
		g_statsTimer = nullptr;
	}
	if (g_cpuUsageInfo) {
		os_cpu_usage_info_destroy(g_cpuUsageInfo);
		g_cpuUsageInfo = nullptr;
	}
	g_obsStatusLabel = nullptr;
	g_platformStatusLabel = nullptr;
	g_lastUpdatedLabel = nullptr;
	g_cpuLabel = nullptr;
	g_memLabel = nullptr;
	g_diskFreeLabel = nullptr;
	g_diskFullInLabel = nullptr;
	g_fpsLabel = nullptr;
	g_renderTimeLabel = nullptr;
	g_renderLagLabel = nullptr;
	g_encodeLagLabel = nullptr;
	g_droppedFramesLabel = nullptr;
	g_totalDataLabel = nullptr;
	g_bitrateLabel = nullptr;
	g_destinationsTable = nullptr;
	g_linksInput = nullptr;
	g_apiKeyInput = nullptr;
	g_keyStatusLabel = nullptr;
	g_pollStatusLabel = nullptr;
	obs_log(LOG_INFO, "plugin unloaded");
}

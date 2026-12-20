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

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

// Pointers to UI elements we update when OBS streaming status changes
static QLabel *g_obsStatusLabel = nullptr;
static QLabel *g_platformStatusLabel = nullptr;
static QLabel *g_lastUpdatedLabel = nullptr;
static QTableWidget *g_destinationsTable = nullptr;

static void update_status_ui(const QString &obsStatus, const QString &obsColor,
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

	if (g_destinationsTable && g_destinationsTable->rowCount() > 0) {
		auto *obsItem = g_destinationsTable->item(0, 2);
		auto *platItem = g_destinationsTable->item(0, 3);
		auto *timeItem = g_destinationsTable->item(0, 4);

		if (obsItem) {
			obsItem->setText(obsStatus);
			obsItem->setForeground(QColor(obsColor));
		}
		if (platItem) {
			platItem->setText(platformStatus);
			platItem->setForeground(QColor(platformColor));
		}
		if (timeItem) {
			timeItem->setText(timestamp);
		}
	}
}

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	QString obsStatus;
	QString obsColor = "#aaaaaa";
	QString platformStatus = "UNKNOWN";
	QString platformColor = "#f39c12";

	switch (event) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTING:
		obsStatus = "STARTING";
		obsColor = "#f39c12";
		platformStatus = "UNKNOWN";
		platformColor = "#f39c12";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		obsStatus = "OBS CONNECTED";
		obsColor = "#2ecc71";
		platformStatus = "UNKNOWN (Not verified yet)";
		platformColor = "#f39c12";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		obsStatus = "STOPPING";
		obsColor = "#f39c12";
		platformStatus = "UNKNOWN";
		platformColor = "#f39c12";
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		obsStatus = "OFFLINE";
		obsColor = "#aaaaaa";
		platformStatus = "OFFLINE";
		platformColor = "#aaaaaa";
		break;
	default:
		return;
	}

	// Safely update Qt widgets on the main UI thread
	if (g_obsStatusLabel) {
		QMetaObject::invokeMethod(
			g_obsStatusLabel,
			[obsStatus, obsColor, platformStatus, platformColor]() {
				update_status_ui(obsStatus, obsColor, platformStatus, platformColor);
			},
			Qt::QueuedConnection);
	}
}

static QWidget *create_monitor_dock(QWidget *parent)
{
	auto *root = new QWidget(parent);
	auto *rootLayout = new QVBoxLayout(root);
	rootLayout->setContentsMargins(6, 6, 6, 6);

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
	g_destinationsTable = new QTableWidget(1, 5, destTab);
	g_destinationsTable->setHorizontalHeaderLabels(
		{"Platform", "Destination", "OBS Output", "Platform Status", "Last Check"});
	g_destinationsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
	g_destinationsTable->verticalHeader()->setVisible(false);
	g_destinationsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);

	g_destinationsTable->setItem(0, 0, new QTableWidgetItem("OBS Main"));
	g_destinationsTable->setItem(0, 1, new QTableWidgetItem("Primary Output"));
	g_destinationsTable->setItem(0, 2, new QTableWidgetItem("OFFLINE"));
	g_destinationsTable->setItem(0, 3, new QTableWidgetItem("OFFLINE"));
	g_destinationsTable->setItem(0, 4, new QTableWidgetItem("--:--:--"));

	destLayout->addWidget(g_destinationsTable);
	tabs->addTab(destTab, "Destinations");

	// 3. Audio Monitor Tab (placeholder)
	auto *audioTab = new QWidget(tabs);
	auto *audioLayout = new QVBoxLayout(audioTab);
	audioLayout->addWidget(new QLabel("Speech-oriented Audio Monitor (Phase 5)", audioTab));
	audioLayout->addStretch();
	tabs->addTab(audioTab, "Audio");

	// 4. Video Monitor Tab (placeholder)
	auto *videoTab = new QWidget(tabs);
	auto *videoLayout = new QVBoxLayout(videoTab);
	videoLayout->addWidget(new QLabel("Programme Video Monitor (Phase 6)", videoTab));
	videoLayout->addStretch();
	tabs->addTab(videoTab, "Video");

	// 5. History Tab (placeholder)
	auto *historyTab = new QWidget(tabs);
	auto *historyLayout = new QVBoxLayout(historyTab);
	historyLayout->addWidget(new QLabel("Persistent SQLite History & Logs (Phase 7)", historyTab));
	historyLayout->addStretch();
	tabs->addTab(historyTab, "History");

	// 6. Settings Tab (placeholder)
	auto *settingsTab = new QWidget(tabs);
	auto *settingsLayout = new QVBoxLayout(settingsTab);
	settingsLayout->addWidget(new QLabel("Platform API & Alert Threshold Settings (Phase 4 & 7)", settingsTab));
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
	g_obsStatusLabel = nullptr;
	g_platformStatusLabel = nullptr;
	g_lastUpdatedLabel = nullptr;
	g_destinationsTable = nullptr;
	obs_log(LOG_INFO, "plugin unloaded");
}

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

#include <QWidget>
#include <QVBoxLayout>
#include <QLabel>
#include <QFrame>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

static QWidget *create_monitor_dock(QWidget *parent)
{
	auto *dockWidget = new QWidget(parent);
	auto *layout = new QVBoxLayout(dockWidget);
	layout->setContentsMargins(12, 12, 12, 12);
	layout->setSpacing(10);

	auto *title = new QLabel("OBS Live Control Monitor", dockWidget);
	title->setStyleSheet("font-size: 16px; font-weight: bold;");

	auto *subtitle = new QLabel("Phase 2 — Native Dock Loaded", dockWidget);
	subtitle->setStyleSheet("color: #2ecc71; font-weight: bold;");

	auto *statusCard = new QFrame(dockWidget);
	statusCard->setFrameShape(QFrame::StyledPanel);
	auto *cardLayout = new QVBoxLayout(statusCard);

	cardLayout->addWidget(new QLabel("OBS Output Status: Waiting for configuration...", statusCard));
	cardLayout->addWidget(new QLabel("Platform Broadcast Status: Not verified yet", statusCard));
	cardLayout->addWidget(new QLabel("Audio Monitor: Pending Phase 5", statusCard));
	cardLayout->addWidget(new QLabel("Video Monitor: Pending Phase 6", statusCard));

	layout->addWidget(title);
	layout->addWidget(subtitle);
	layout->addWidget(statusCard);
	layout->addStretch();

	return dockWidget;
}

bool obs_module_load(void)
{
	obs_log(LOG_INFO, "plugin loaded successfully (version %s)", PLUGIN_VERSION);

	QWidget *dockWidget = create_monitor_dock(nullptr);
	obs_frontend_add_dock_by_id("obs_live_control_monitor", "OBS Live Control Monitor", dockWidget);

	return true;
}

void obs_module_unload(void)
{
	obs_log(LOG_INFO, "plugin unloaded");
}

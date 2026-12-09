/******************************************************************************
    Copyright (C) 2026 by OBS Project contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <http://www.gnu.org/licenses/>.
******************************************************************************/

#include "SilenceMonitor.hpp"

#include <OBSApp.hpp>

#include <qt-wrappers.hpp>
#include <util/platform.h>

#include <QApplication>
#include <QMessageBox>
#include <QTimer>
#include <QWidget>

#include <vector>

#include "moc_SilenceMonitor.cpp"

namespace {
constexpr uint64_t NsPerSec = 1000000000ULL;

int GetThresholdSeconds()
{
	int seconds = (int)config_get_int(App()->GetUserConfig(), "BasicWindow", "SilenceWarningSeconds");
	return seconds > 0 ? seconds : SilenceMonitor::DefaultSeconds;
}
} // namespace

SilenceMonitor::SilenceMonitor(QWidget *parent) : QObject(parent), parentWidget(parent)
{
	timer = new QTimer(this);
	timer->setInterval(1000);
	connect(timer, &QTimer::timeout, this, &SilenceMonitor::Check);
}

SilenceMonitor::~SilenceMonitor()
{
	Stop();
}

bool SilenceMonitor::IsEnabledFor(obs_source_t *source)
{
	if (!source) {
		return false;
	}
	OBSDataAutoRelease priv = obs_source_get_private_settings(source);
	return obs_data_get_bool(priv, PrivateSettingKey);
}

void SilenceMonitor::SetEnabledFor(obs_source_t *source, bool enabled)
{
	if (!source) {
		return;
	}
	OBSDataAutoRelease priv = obs_source_get_private_settings(source);
	obs_data_set_bool(priv, PrivateSettingKey, enabled);
}

void SilenceMonitor::Start()
{
	if (active) {
		return;
	}
	active = true;
	Refresh();
	timer->start();
}

void SilenceMonitor::Stop()
{
	if (!active) {
		return;
	}
	active = false;
	timer->stop();

	while (!entries.empty()) {
		RemoveEntry(entries.begin());
	}
}

void SilenceMonitor::AudioCallback(void *param, obs_source_t *, const struct audio_data *data, bool)
{
	Entry *entry = static_cast<Entry *>(param);
	if (!data || !data->frames) {
		return;
	}

	/* Audio passed to capture callbacks is always float planar, pre-volume
	 * and pre-mute, so this is the raw signal coming from the device. */
	size_t channels = audio_output_get_channels(obs_get_audio());

	for (size_t ch = 0; ch < channels && ch < MAX_AV_PLANES; ch++) {
		const float *samples = reinterpret_cast<const float *>(data->data[ch]);
		if (!samples) {
			continue;
		}
		for (uint32_t i = 0; i < data->frames; i++) {
			if (samples[i] != 0.0f) {
				entry->lastSignalNs.store(os_gettime_ns(), std::memory_order_relaxed);
				return;
			}
		}
	}
}

void SilenceMonitor::AddSource(obs_source_t *source)
{
	std::string uuid = obs_source_get_uuid(source);
	if (entries.count(uuid)) {
		return;
	}

	auto entry = std::make_unique<Entry>();
	entry->source = source;
	entry->lastSignalNs = os_gettime_ns();

	obs_source_add_audio_capture_callback(source, AudioCallback, entry.get());
	entries.emplace(uuid, std::move(entry));
}

void SilenceMonitor::RemoveEntry(std::map<std::string, std::unique_ptr<Entry>>::iterator it)
{
	/* Removing the callback takes the source's callback mutex, so once this
	 * returns the audio thread can no longer touch the entry. */
	obs_source_remove_audio_capture_callback(it->second->source, AudioCallback, it->second.get());
	entries.erase(it);
}

void SilenceMonitor::Refresh()
{
	if (!active) {
		return;
	}

	std::vector<OBSSource> flagged;
	auto enumCb = [](void *param, obs_source_t *source) {
		auto list = static_cast<std::vector<OBSSource> *>(param);
		uint32_t flags = obs_source_get_output_flags(source);
		if ((flags & OBS_SOURCE_AUDIO) != 0 && SilenceMonitor::IsEnabledFor(source)) {
			list->emplace_back(source);
		}
		return true;
	};
	obs_enum_sources(enumCb, &flagged);

	for (auto it = entries.begin(); it != entries.end();) {
		bool keep = false;
		for (auto &src : flagged) {
			if (src.Get() == it->second->source.Get()) {
				keep = true;
				break;
			}
		}
		if (!keep || obs_source_removed(it->second->source)) {
			auto next = std::next(it);
			RemoveEntry(it);
			it = next;
		} else {
			++it;
		}
	}

	for (auto &src : flagged) {
		AddSource(src);
	}
}

void SilenceMonitor::Check()
{
	if (!active) {
		return;
	}

	Refresh();

	uint64_t now = os_gettime_ns();
	uint64_t threshold = (uint64_t)GetThresholdSeconds() * NsPerSec;

	QStringList silent;

	for (auto &[uuid, entry] : entries) {
		/* A source that isn't being used in the output (e.g. it's in a
		 * different scene) isn't recorded, so don't count that time. */
		if (!obs_source_active(entry->source)) {
			if (!entry->inactiveSinceNs) {
				entry->inactiveSinceNs = now;
			}
			continue;
		}
		if (entry->inactiveSinceNs) {
			entry->lastSignalNs.store(now, std::memory_order_relaxed);
			entry->inactiveSinceNs = 0;
		}

		uint64_t last = entry->lastSignalNs.load(std::memory_order_relaxed);
		bool isSilent = now > last && (now - last) >= threshold;

		if (!isSilent) {
			/* Audio came back: allow warning again if it drops later */
			entry->warned = false;
			continue;
		}

		if (!entry->warned) {
			entry->warned = true;
			const char *name = obs_source_get_name(entry->source);
			silent << QT_UTF8(name ? name : "");
			blog(LOG_WARNING, "Silence warning: source '%s' has produced no audio for %d seconds", name,
			     GetThresholdSeconds());
		}
	}

	if (!silent.isEmpty()) {
		ShowWarning(silent);
	}
}

void SilenceMonitor::ShowWarning(const QStringList &names)
{
	QString list;
	for (const QString &name : names) {
		list += QStringLiteral("<br>• <b>") + name.toHtmlEscaped() + QStringLiteral("</b>");
	}

	QString text = QTStr("SilenceWarning.Text").arg(GetThresholdSeconds()) + QStringLiteral("<br>") + list;

	if (dialog) {
		/* A warning is already open: append instead of stacking dialogs */
		dialog->setText(dialog->text() + list);
		dialog->raise();
		dialog->activateWindow();
		return;
	}

	QMessageBox *box = new QMessageBox(QMessageBox::Warning, QTStr("SilenceWarning.Title"), text, QMessageBox::Ok,
					   parentWidget);
	box->setTextFormat(Qt::RichText);
	box->setAttribute(Qt::WA_DeleteOnClose);
	box->setModal(false);
	box->setWindowFlag(Qt::WindowStaysOnTopHint, true);
	dialog = box;
	box->show();
	box->raise();
	box->activateWindow();
	QApplication::beep();
}

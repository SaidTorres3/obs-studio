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

#pragma once

#include <obs.hpp>

#include <QObject>
#include <QPointer>

#include <atomic>
#include <map>
#include <memory>
#include <string>

class QMessageBox;
class QTimer;
class QWidget;

/* Watches audio sources flagged with "Warn if no audio" while recording or the
 * replay buffer is active. If a flagged source produces absolutely no signal
 * (every sample exactly zero, or no audio data at all) for the configured
 * amount of time, a warning dialog is shown. */
class SilenceMonitor : public QObject {
	Q_OBJECT

public:
	static constexpr const char *PrivateSettingKey = "silence_warning";
	static constexpr int DefaultSeconds = 30;

	explicit SilenceMonitor(QWidget *parent);
	~SilenceMonitor();

	void Start();
	void Stop();
	bool Active() const { return active; }

	/* Re-read which sources are flagged (call after toggling the option) */
	void Refresh();

	static bool IsEnabledFor(obs_source_t *source);
	static void SetEnabledFor(obs_source_t *source, bool enabled);

private:
	struct Entry {
		OBSSource source;
		std::atomic<uint64_t> lastSignalNs{0};
		uint64_t inactiveSinceNs = 0;
		bool warned = false;
	};

	static void AudioCallback(void *param, obs_source_t *source, const struct audio_data *data, bool muted);

	void AddSource(obs_source_t *source);
	void RemoveEntry(std::map<std::string, std::unique_ptr<Entry>>::iterator it);
	void Check();
	void ShowWarning(const QStringList &names);

	QWidget *parentWidget;
	QTimer *timer;
	QPointer<QMessageBox> dialog;
	bool active = false;
	std::map<std::string, std::unique_ptr<Entry>> entries;
};

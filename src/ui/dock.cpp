#include "dock.hpp"
#include "song-dialog.hpp"
#include "../chat/twitch-chat.hpp"
#include "../core/csv.hpp"
#include "../core/matcher.hpp"
#include "../plugin-support.hpp"
#include "../update/changelog.hpp"
#include "../update/updater.hpp"
#include "../web/publisher.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDesktopServices>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace acsl {

namespace {

const int kIdRole = Qt::UserRole + 1;

QTableWidget *makeTable(const QStringList &headers, QWidget *parent)
{
	auto *t = new QTableWidget(0, int(headers.size()), parent);
	t->setHorizontalHeaderLabels(headers);
	t->verticalHeader()->hide();
	t->verticalHeader()->setDefaultSectionSize(t->fontMetrics().height() + 10);
	t->setSelectionBehavior(QAbstractItemView::SelectRows);
	t->setEditTriggers(QAbstractItemView::NoEditTriggers);
	t->setShowGrid(false);
	t->setAlternatingRowColors(true);
	t->setWordWrap(false);
	t->horizontalHeader()->setHighlightSections(false);
	t->horizontalHeader()->setStretchLastSection(true);
	return t;
}

// Texto emergente a prueba de HTML: lo que llega del chat (nombres, canciones fuera de
// lista) se muestra tal cual, nunca se interpreta como formato.
QString plainTip(const QStringList &lines)
{
	QStringList escaped;
	for (const QString &line : lines)
		escaped << line.toHtmlEscaped();
	return QStringLiteral("<p style='white-space:pre-wrap'>") + escaped.join(QStringLiteral("<br>")) +
	       QStringLiteral("</p>");
}

QTableWidgetItem *textItem(const QString &text, int id = 0)
{
	auto *item = new QTableWidgetItem(text);
	item->setData(kIdRole, id);
	if (!text.isEmpty())
		item->setToolTip(plainTip({text}));
	return item;
}

// Celda que se ordena como numero (o fecha) aunque muestre otro texto.
class SortItem : public QTableWidgetItem {
public:
	SortItem(const QString &text, qint64 key, int id) : QTableWidgetItem(text), m_key(key) { setData(kIdRole, id); }
	bool operator<(const QTableWidgetItem &other) const override
	{
		if (const auto *o = dynamic_cast<const SortItem *>(&other))
			return m_key < o->m_key;
		return QTableWidgetItem::operator<(other);
	}

private:
	qint64 m_key;
};

QString shortDate(const QDateTime &dt)
{
	if (!dt.isValid())
		return QStringLiteral("—");
	return QLocale().toString(dt.toLocalTime().date(), QLocale::ShortFormat);
}

// Casilla numerica que no reacciona a la rueda del raton: asi, al desplazar los ajustes,
// no se cambia un valor por pasar el cursor por encima.
class SpinBox : public QSpinBox {
public:
	using QSpinBox::QSpinBox;

protected:
	void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

QPushButton *button(const QString &text, const QString &tip, QWidget *parent)
{
	auto *b = new QPushButton(text, parent);
	b->setToolTip(tip);
	return b;
}

} // namespace

Dock::Dock(Store *store, TwitchChat *chat, Publisher *publisher, Updater *updater, QWidget *parent)
	: QWidget(parent), m_store(store), m_chat(chat), m_publisher(publisher), m_updater(updater)
{
	setMinimumWidth(320);

	// --- cabecera: estado del chat y pedidos abiertos/cerrados
	m_chatStatus = new QLabel(this);
	m_chatStatus->setTextFormat(Qt::RichText);
	m_requestsToggle = new QPushButton(this);
	m_requestsToggle->setCheckable(true);
	connect(m_requestsToggle, &QPushButton::clicked, this, [this](bool on) {
		if (m_store)
			m_store->setRequestsOpen(on);
	});
	auto *top = new QHBoxLayout;
	top->addWidget(m_chatStatus, 1);
	top->addWidget(m_requestsToggle);

	// --- sonando ahora
	auto *npBox = new QGroupBox(T("Dock.NowPlaying"), this);
	m_npTitle = new QLabel(npBox);
	QFont big = m_npTitle->font();
	big.setPointSizeF(big.pointSizeF() * 1.25);
	big.setBold(true);
	m_npTitle->setFont(big);
	m_npTitle->setWordWrap(true);
	m_npTitle->setTextFormat(Qt::PlainText);
	m_npSub = new QLabel(npBox);
	m_npSub->setWordWrap(true);
	m_npSub->setTextFormat(Qt::PlainText);
	m_btnNext = button(T("Dock.Next"), T("Dock.Next.Tip"), npBox);
	m_btnFinish = button(T("Dock.Finish"), T("Dock.Finish.Tip"), npBox);
	m_btnSkip = button(T("Dock.Skip"), T("Dock.Skip.Tip"), npBox);
	connect(m_btnNext, &QPushButton::clicked, this, [this]() {
		if (m_store)
			m_store->next();
	});
	connect(m_btnFinish, &QPushButton::clicked, this, [this]() {
		if (m_store)
			m_store->finishPlaying();
	});
	connect(m_btnSkip, &QPushButton::clicked, this, [this]() {
		if (m_store)
			m_store->skipPlaying();
	});
	auto *npButtons = new QHBoxLayout;
	npButtons->addWidget(m_btnNext, 1);
	npButtons->addWidget(m_btnFinish);
	npButtons->addWidget(m_btnSkip);
	auto *npLayout = new QVBoxLayout(npBox);
	npLayout->addWidget(m_npTitle);
	npLayout->addWidget(m_npSub);
	npLayout->addLayout(npButtons);

	// --- barra en pantalla: una casilla por panel, en el mismo orden en que se ven
	auto *barRow = new QHBoxLayout;
	auto *barLabel = new QLabel(T("Dock.Bar"), this);
	barLabel->setToolTip(T("Dock.Bar.Tip"));
	barRow->addWidget(barLabel);
	const char *barKeys[3] = {"Dock.Bar.List", "Dock.Bar.Now", "Dock.Bar.Queue"};
	for (int i : {1, 2, 0}) { // en el orden en que se ven: sonando, cola, lista
		m_barSection[i] = new QCheckBox(T(barKeys[i]), this);
		m_barSection[i]->setToolTip(T("Dock.Bar.Tip"));
		connect(m_barSection[i], &QCheckBox::toggled, this, [this, i](bool on) {
			if (m_store)
				m_store->setBarSection(i, on);
		});
		barRow->addWidget(m_barSection[i]);
	}
	barRow->addStretch(1);

	// --- pagina web: un clic la publica y deja el enlace copiado
	if (publisher && publisher->available()) {
		m_webTop = new QWidget(this);
		m_webTopLabel = new QLabel(m_webTop);
		m_webTopLabel->setTextFormat(Qt::RichText);
		m_webTopLabel->setOpenExternalLinks(true);
		m_webTopLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
		m_webTopLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); // un enlace largo no ensancha el panel
		m_webTopButton = new QPushButton(m_webTop);
		connect(m_webTopButton, &QPushButton::clicked, this, &Dock::webTopClicked);
		auto *webRow = new QHBoxLayout(m_webTop);
		webRow->setContentsMargins(0, 0, 0, 0);
		webRow->addWidget(m_webTopLabel, 1);
		webRow->addWidget(m_webTopButton);
	}

	// --- actualizacion: solo aparece cuando hay una version nueva o ya quedo instalada
	if (updater) {
		m_updateRow = new QWidget(this);
		m_updateLabel = new QLabel(m_updateRow);
		m_updateLabel->setTextFormat(Qt::RichText);
		m_updateLabel->setWordWrap(true);
		m_updateButton = new QPushButton(m_updateRow);
		connect(m_updateButton, &QPushButton::clicked, this, [this]() {
			if (!m_updater)
				return;
			const Updater::State st = m_updater->state();
			const bool canRun = m_updater->canInstall() && !m_updater->latest().assetUrl.isEmpty();
			if ((st == Updater::State::Available || st == Updater::State::Error) && canRun)
				m_updater->install();
			else if (!m_updater->latest().pageUrl.isEmpty())
				QDesktopServices::openUrl(QUrl(m_updater->latest().pageUrl));
		});
		auto *updateLayout = new QHBoxLayout(m_updateRow);
		updateLayout->setContentsMargins(0, 0, 0, 0);
		updateLayout->addWidget(m_updateLabel, 1);
		updateLayout->addWidget(m_updateButton);
		m_updateRow->hide();
		connect(updater, &Updater::stateChanged, this, &Dock::refreshUpdate);
	}

	// --- pestanas
	m_tabs = new QTabWidget(this);
	m_tabs->addTab(buildQueueTab(), T("Tab.Queue"));
	m_tabs->addTab(buildSongsTab(), T("Tab.Songs"));
	m_tabs->addTab(buildHistoryTab(), T("Tab.History"));
	m_tabs->addTab(buildSettingsTab(), T("Tab.Settings"));

	auto *layout = new QVBoxLayout(this);
	layout->setContentsMargins(6, 6, 6, 6);
	layout->addLayout(top);
	layout->addWidget(npBox);
	layout->addLayout(barRow);
	if (m_webTop)
		layout->addWidget(m_webTop);
	if (m_updateRow)
		layout->addWidget(m_updateRow);
	layout->addWidget(m_tabs, 1);

	// varias modificaciones seguidas = un solo repintado
	m_refreshTimer.setSingleShot(true);
	m_refreshTimer.setInterval(0);
	connect(&m_refreshTimer, &QTimer::timeout, this, &Dock::refresh);
	connect(store, &Store::changed, &m_refreshTimer, qOverload<>(&QTimer::start));
	connect(chat, &TwitchChat::stateChanged, this, &Dock::refreshChatStatus);
	if (publisher) {
		connect(publisher, &Publisher::stateChanged, this, &Dock::refreshWebStatus);
		connect(store, &Store::settingsChanged, this, &Dock::refreshWebStatus);
	}

	loadSettings();
	refresh();
	refreshChatStatus();
	refreshWebStatus();
	refreshUpdate();
	// biblioteca vacia: lo primero es crearla
	if (store->songs().isEmpty())
		m_tabs->setCurrentIndex(1);
}

// ------------------------------------------------------------------- cola

QWidget *Dock::buildQueueTab()
{
	auto *page = new QWidget(this);
	m_queue = makeTable({QStringLiteral("#"), T("Col.Song"), T("Col.RequestedBy")}, page);
	m_queue->setSelectionMode(QAbstractItemView::SingleSelection);
	m_queue->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	m_queue->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
	m_queue->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	m_queue->horizontalHeader()->setStretchLastSection(false);

	m_btnPlayQueue = button(T("Queue.Play"), T("Queue.Play.Tip"), page);
	// flechas del propio tema: un boton de texto tan estrecho se queda sin sitio para el caracter
	m_btnUp = new QToolButton(page);
	m_btnUp->setArrowType(Qt::UpArrow);
	m_btnUp->setToolTip(T("Queue.Up.Tip"));
	m_btnDown = new QToolButton(page);
	m_btnDown->setArrowType(Qt::DownArrow);
	m_btnDown->setToolTip(T("Queue.Down.Tip"));
	m_btnRemoveQueue = button(T("Queue.Remove"), T("Queue.Remove.Tip"), page);
	m_btnClearQueue = button(T("Queue.Clear"), T("Queue.Clear.Tip"), page);

	auto play = [this]() {
		const int id = selectedQueueId();
		if (m_store && id)
			m_store->playQueueItem(id);
	};
	connect(m_btnPlayQueue, &QPushButton::clicked, this, play);
	connect(m_queue, &QTableWidget::cellDoubleClicked, this, play);
	connect(m_btnUp, &QToolButton::clicked, this, [this]() {
		if (m_store)
			m_store->moveQueueItem(selectedQueueId(), -1);
	});
	connect(m_btnDown, &QToolButton::clicked, this, [this]() {
		if (m_store)
			m_store->moveQueueItem(selectedQueueId(), +1);
	});
	connect(m_btnRemoveQueue, &QPushButton::clicked, this, [this]() {
		if (m_store)
			m_store->removeQueueItem(selectedQueueId());
	});
	connect(m_btnClearQueue, &QPushButton::clicked, this, [this]() {
		if (!m_store || m_store->queue().isEmpty())
			return;
		if (QMessageBox::question(this, T("Queue.Clear"), T("Queue.Clear.Confirm").arg(m_store->queue().size())) ==
		    QMessageBox::Yes)
			m_store->clearQueue();
	});
	connect(m_queue, &QTableWidget::itemSelectionChanged, this, [this]() {
		const bool any = selectedQueueId() != 0;
		m_btnPlayQueue->setEnabled(any);
		m_btnUp->setEnabled(any);
		m_btnDown->setEnabled(any);
		m_btnRemoveQueue->setEnabled(any);
	});

	auto *buttons = new QHBoxLayout;
	buttons->addWidget(m_btnPlayQueue, 1);
	buttons->addWidget(m_btnUp);
	buttons->addWidget(m_btnDown);
	buttons->addWidget(m_btnRemoveQueue);
	buttons->addWidget(m_btnClearQueue);

	auto *layout = new QVBoxLayout(page);
	layout->setContentsMargins(4, 6, 4, 4);
	layout->addWidget(m_queue, 1);
	layout->addLayout(buttons);
	return page;
}

int Dock::selectedQueueId() const
{
	const QList<QTableWidgetItem *> items = m_queue->selectedItems();
	return items.isEmpty() ? 0 : items.first()->data(kIdRole).toInt();
}

// -------------------------------------------------------------- biblioteca

QWidget *Dock::buildSongsTab()
{
	auto *page = new QWidget(this);

	// alta rapida: escribir titulo y artista y Enter
	m_addTitle = new QLineEdit(page);
	m_addTitle->setPlaceholderText(T("Songs.AddTitle"));
	m_addArtist = new QLineEdit(page);
	m_addArtist->setPlaceholderText(T("Songs.AddArtist"));
	auto *btnAdd = button(T("Songs.Add"), T("Songs.Add.Tip"), page);
	connect(btnAdd, &QPushButton::clicked, this, &Dock::quickAdd);
	connect(m_addTitle, &QLineEdit::returnPressed, this, [this]() {
		if (m_addArtist->text().isEmpty())
			m_addArtist->setFocus(); // Enter en el titulo pasa al artista
		else
			quickAdd();
	});
	connect(m_addArtist, &QLineEdit::returnPressed, this, &Dock::quickAdd);
	auto *addRow = new QHBoxLayout;
	addRow->addWidget(m_addTitle, 3);
	addRow->addWidget(m_addArtist, 2);
	addRow->addWidget(btnAdd);

	m_search = new QLineEdit(page);
	m_search->setPlaceholderText(T("Songs.Search"));
	m_search->setClearButtonEnabled(true);
	m_category = new QComboBox(page);
	connect(m_search, &QLineEdit::textChanged, this, &Dock::refreshSongs);
	connect(m_category, qOverload<int>(&QComboBox::currentIndexChanged), this, &Dock::refreshSongs);
	auto *filterRow = new QHBoxLayout;
	filterRow->addWidget(m_search, 3);
	filterRow->addWidget(m_category, 2);

	m_songs = makeTable({T("Col.Number"), T("Col.Title"), T("Col.Artist"), T("Col.Categories"), T("Col.Times")},
			    page);
	m_songs->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_songs->setSortingEnabled(true);
	m_songs->sortByColumn(0, Qt::AscendingOrder);
	// Titulo y artista se reparten el ancho que sobre: sin barra horizontal en un panel estrecho.
	QHeaderView *header = m_songs->horizontalHeader();
	header->setStretchLastSection(false);
	header->setMinimumSectionSize(34);
	header->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(1, QHeaderView::Stretch);
	header->setSectionResizeMode(2, QHeaderView::Stretch);
	header->setSectionResizeMode(3, QHeaderView::Interactive);
	header->setSectionResizeMode(4, QHeaderView::ResizeToContents);
	m_songs->setColumnWidth(3, 92);
	m_songs->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	connect(m_songs, &QTableWidget::cellDoubleClicked, this, &Dock::editSelectedSong);

	m_btnPlaySong = button(T("Songs.Play"), T("Songs.Play.Tip"), page);
	m_btnQueueSong = button(T("Songs.Queue"), T("Songs.Queue.Tip"), page);
	m_btnEdit = button(T("Songs.Edit"), T("Songs.Edit.Tip"), page);
	m_btnDelete = button(T("Songs.Delete"), T("Songs.Delete.Tip"), page);
	auto *more = new QToolButton(page);
	more->setText(QStringLiteral("CSV"));
	more->setToolTip(T("Songs.Csv.Tip"));
	more->setPopupMode(QToolButton::InstantPopup);
	auto *menu = new QMenu(more);
	connect(menu->addAction(T("Songs.Import")), &QAction::triggered, this, &Dock::importCsv);
	connect(menu->addAction(T("Songs.Export")), &QAction::triggered, this, &Dock::exportCsv);
	more->setMenu(menu);

	connect(m_btnPlaySong, &QPushButton::clicked, this, [this]() {
		const QList<int> ids = selectedSongIds();
		if (m_store && !ids.isEmpty())
			m_store->playSong(ids.first());
	});
	connect(m_btnQueueSong, &QPushButton::clicked, this, [this]() {
		if (!m_store)
			return;
		for (int id : selectedSongIds())
			m_store->requestSong(QString(), id, QStringLiteral("manual"), true);
	});
	connect(m_btnEdit, &QPushButton::clicked, this, &Dock::editSelectedSong);
	connect(m_btnDelete, &QPushButton::clicked, this, &Dock::deleteSelectedSongs);
	connect(m_songs, &QTableWidget::itemSelectionChanged, this, [this]() {
		const int n = int(selectedSongIds().size());
		m_btnPlaySong->setEnabled(n == 1);
		m_btnQueueSong->setEnabled(n >= 1);
		m_btnEdit->setEnabled(n == 1);
		m_btnDelete->setEnabled(n >= 1);
	});

	m_songCount = new QLabel(page);
	m_songCount->setEnabled(false);

	auto *buttons = new QHBoxLayout;
	buttons->addWidget(m_btnPlaySong, 1);
	buttons->addWidget(m_btnQueueSong, 1);
	buttons->addWidget(m_btnEdit);
	buttons->addWidget(m_btnDelete);
	buttons->addWidget(more);

	auto *layout = new QVBoxLayout(page);
	layout->setContentsMargins(4, 6, 4, 4);
	layout->addLayout(addRow);
	layout->addLayout(filterRow);
	layout->addWidget(m_songs, 1);
	layout->addWidget(m_songCount);
	layout->addLayout(buttons);
	return page;
}

QList<int> Dock::selectedSongIds() const
{
	QList<int> ids;
	const QModelIndexList rows = m_songs->selectionModel()->selectedRows();
	for (const QModelIndex &idx : rows)
		if (QTableWidgetItem *item = m_songs->item(idx.row(), 0))
			ids << item->data(kIdRole).toInt();
	return ids;
}

void Dock::quickAdd()
{
	if (!m_store)
		return;
	const QString title = m_addTitle->text().simplified();
	if (title.isEmpty()) {
		m_addTitle->setFocus();
		return;
	}
	const QString artist = m_addArtist->text().simplified();
	// evitar duplicados exactos
	for (const Song &s : m_store->songs())
		if (normalizeText(s.title) == normalizeText(title) && normalizeText(s.artist) == normalizeText(artist)) {
			QMessageBox::information(this, T("Songs.Add"), T("Songs.Duplicate").arg(s.display()).arg(s.id));
			return;
		}
	// la categoria filtrada se aplica a la cancion nueva: comodo para cargar por tandas
	QStringList categories;
	if (m_category->currentIndex() > 0)
		categories << m_category->currentText();
	m_store->addSong(title, artist, categories);
	m_addTitle->clear();
	m_addArtist->clear();
	m_addTitle->setFocus();
}

void Dock::editSelectedSong()
{
	if (!m_store)
		return;
	const QList<int> ids = selectedSongIds();
	if (ids.size() != 1)
		return;
	const Song *current = m_store->song(ids.first());
	if (!current)
		return;
	SongDialog dialog(*current, m_store->categories(), this);
	if (dialog.exec() == QDialog::Accepted && m_store)
		m_store->updateSong(dialog.song());
}

void Dock::deleteSelectedSongs()
{
	if (!m_store)
		return;
	const QList<int> ids = selectedSongIds();
	if (ids.isEmpty())
		return;
	QString question;
	if (ids.size() == 1) {
		const Song *s = m_store->song(ids.first());
		question = T("Songs.Delete.One").arg(s ? s->display() : QString());
	} else {
		question = T("Songs.Delete.Many").arg(ids.size());
	}
	if (QMessageBox::question(this, T("Songs.Delete"), question) == QMessageBox::Yes && m_store)
		m_store->removeSongs(ids);
}

void Dock::importCsv()
{
	const QString path = QFileDialog::getOpenFileName(this, T("Songs.Import"), QString(),
							  T("Songs.Csv.Filter"));
	if (path.isEmpty() || !m_store)
		return;
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly)) {
		QMessageBox::warning(this, T("Songs.Import"), T("Songs.Import.Failed"));
		return;
	}
	const QByteArray bytes = f.read(8 * 1024 * 1024);
	// UTF-8 es lo normal; si no cuadra (Excel antiguo), se lee con la codificacion del sistema
	QString text = QString::fromUtf8(bytes);
	if (text.contains(QChar(QChar::ReplacementCharacter)))
		text = QString::fromLocal8Bit(bytes);
	const QList<Song> songs = parseSongsCsv(text);
	if (songs.isEmpty()) {
		QMessageBox::warning(this, T("Songs.Import"), T("Songs.Import.Empty"));
		return;
	}
	int updated = 0;
	const int added = m_store->importSongs(songs, &updated);
	QMessageBox::information(this, T("Songs.Import"), T("Songs.Import.Done").arg(added).arg(updated));
}

void Dock::exportCsv()
{
	if (!m_store)
		return;
	QString path = QFileDialog::getSaveFileName(this, T("Songs.Export"), QStringLiteral("canciones.csv"),
						    T("Songs.Csv.Filter"));
	if (path.isEmpty())
		return;
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		QMessageBox::warning(this, T("Songs.Export"), T("Songs.Export.Failed"));
		return;
	}
	f.write("\xEF\xBB\xBF"); // BOM: Excel abre bien los acentos
	f.write(songsToCsv(m_store->songs()).toUtf8());
}

// ---------------------------------------------------------------- historial

QWidget *Dock::buildHistoryTab()
{
	auto *page = new QWidget(this);
	m_history = makeTable({T("Col.When"), T("Col.Song"), T("Col.RequestedBy")}, page);
	m_history->setSelectionMode(QAbstractItemView::SingleSelection);
	m_history->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
	m_history->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
	m_history->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
	m_history->horizontalHeader()->setStretchLastSection(false);
	auto *clear = button(T("History.Clear"), T("History.Clear.Tip"), page);
	connect(clear, &QPushButton::clicked, this, [this]() {
		if (!m_store || m_store->history().isEmpty())
			return;
		if (QMessageBox::question(this, T("History.Clear"), T("History.Clear.Confirm")) == QMessageBox::Yes)
			m_store->clearHistory();
	});
	auto *row = new QHBoxLayout;
	row->addStretch(1);
	row->addWidget(clear);
	auto *layout = new QVBoxLayout(page);
	layout->setContentsMargins(4, 6, 4, 4);
	layout->addWidget(m_history, 1);
	layout->addLayout(row);
	return page;
}

// ------------------------------------------------------------------ ajustes

QWidget *Dock::buildSettingsTab()
{
	auto *inner = new QWidget(this);

	m_channel = new QLineEdit(inner);
	m_channel->setPlaceholderText(T("Settings.Channel.Hint"));

	m_perUser = new SpinBox(inner);
	m_perUser->setRange(0, 50);
	m_perUser->setSpecialValueText(T("Settings.NoLimit"));
	m_maxQueue = new SpinBox(inner);
	m_maxQueue->setRange(0, 500);
	m_maxQueue->setSpecialValueText(T("Settings.NoLimit"));
	m_listSeconds = new SpinBox(inner);
	m_listSeconds->setRange(5, 600);
	m_listSeconds->setSuffix(QStringLiteral(" s"));
	m_offList = new QCheckBox(T("Settings.OffList"), inner);

	auto *rules = new QGroupBox(T("Settings.Rules"), inner);
	auto *rulesForm = new QFormLayout(rules);
	rulesForm->addRow(T("Settings.PerUser"), m_perUser);
	rulesForm->addRow(T("Settings.MaxQueue"), m_maxQueue);
	rulesForm->addRow(T("Settings.ListSeconds"), m_listSeconds);
	rulesForm->addRow(m_offList);

	// Pagina web publica (solo si esta version del plugin trae el servicio configurado)
	QGroupBox *web = nullptr;
	if (m_publisher && m_publisher->available()) {
		web = new QGroupBox(T("Web.Title"), inner);
		auto *webHelp = new QLabel(T("Web.Help"), web);
		webHelp->setWordWrap(true);
		webHelp->setEnabled(false);
		m_webEnabled = new QCheckBox(T("Web.Enable"), web);
		connect(m_webEnabled, &QCheckBox::toggled, this, &Dock::setWebEnabled); // se aplica al momento, sin "Guardar"
		m_webLink = new QLabel(web);
		m_webLink->setTextFormat(Qt::RichText);
		m_webLink->setOpenExternalLinks(true);
		m_webLink->setTextInteractionFlags(Qt::TextBrowserInteraction);
		m_webLink->setWordWrap(true);
		m_webCopy = button(T("Web.Copy"), T("Web.Copy.Tip"), web);
		connect(m_webCopy, &QPushButton::clicked, this, [this]() {
			if (m_publisher)
				QGuiApplication::clipboard()->setText(m_publisher->pageUrl());
		});
		m_webStatus = new QLabel(web);
		m_webStatus->setWordWrap(true);
		m_webStatus->setTextFormat(Qt::PlainText);
		auto *linkRow = new QHBoxLayout;
		linkRow->addWidget(m_webLink, 1);
		linkRow->addWidget(m_webCopy);
		// Banner de la pagina: una imagen propia o el automatico con el nombre del canal
		auto *bannerTitle = new QLabel(T("Web.Banner"), web);
		m_bannerPreview = new QLabel(web);
		m_bannerPreview->setVisible(false);
		m_bannerInfo = new QLabel(web);
		m_bannerInfo->setWordWrap(true);
		m_bannerInfo->setTextFormat(Qt::PlainText);
		auto *bannerChoose = button(T("Web.Banner.Choose"), T("Web.Banner.Choose.Tip"), web);
		connect(bannerChoose, &QPushButton::clicked, this, &Dock::chooseBanner);
		m_bannerRemove = button(T("Web.Banner.Remove"), T("Web.Banner.Remove.Tip"), web);
		connect(m_bannerRemove, &QPushButton::clicked, this, &Dock::removeBanner);
		auto *bannerRow = new QHBoxLayout;
		bannerRow->addWidget(bannerChoose);
		bannerRow->addWidget(m_bannerRemove);
		bannerRow->addStretch(1);
		auto *webLayout = new QVBoxLayout(web);
		webLayout->addWidget(webHelp);
		webLayout->addWidget(m_webEnabled);
		webLayout->addLayout(linkRow);
		webLayout->addWidget(m_webStatus);
		webLayout->addSpacing(6);
		webLayout->addWidget(bannerTitle);
		webLayout->addWidget(m_bannerPreview);
		webLayout->addWidget(m_bannerInfo);
		webLayout->addLayout(bannerRow);
	}

	// Actualizaciones
	QGroupBox *updates = nullptr;
	if (m_updater) {
		updates = new QGroupBox(T("Update.Title"), inner);
		m_autoUpdate = new QCheckBox(T("Update.Auto"), updates);
		m_autoUpdate->setToolTip(T("Update.Auto.Tip"));
		connect(m_autoUpdate, &QCheckBox::toggled, this, [this](bool on) { // se aplica al momento
			if (!m_store)
				return;
			Settings c = m_store->settings();
			if (c.autoUpdate == on)
				return;
			c.autoUpdate = on;
			m_store->setSettings(c);
		});
		m_updateStatus = new QLabel(updates);
		m_updateStatus->setWordWrap(true);
		m_updateStatus->setTextFormat(Qt::PlainText);
		m_updateCheck = button(T("Update.CheckNow"), T("Update.CheckNow.Tip"), updates);
		connect(m_updateCheck, &QPushButton::clicked, this, [this]() {
			if (m_updater)
				m_updater->check();
		});
		m_whatsNew = button(T("WhatsNew.Button"), T("WhatsNew.Button.Tip"), updates);
		connect(m_whatsNew, &QPushButton::clicked, this, [this]() { showWhatsNew(false); });
		auto *checkRow = new QHBoxLayout;
		checkRow->addWidget(m_updateStatus, 1);
		checkRow->addWidget(m_whatsNew);
		checkRow->addWidget(m_updateCheck);
		auto *updatesLayout = new QVBoxLayout(updates);
		updatesLayout->addWidget(m_autoUpdate);
		updatesLayout->addLayout(checkRow);
	}

	auto *save = button(T("Settings.Save"), T("Settings.Save.Tip"), inner);
	m_settingsSaved = new QLabel(inner);
	connect(save, &QPushButton::clicked, this, &Dock::saveSettings);
	connect(m_channel, &QLineEdit::returnPressed, this, &Dock::saveSettings);
	auto *saveRow = new QHBoxLayout;
	saveRow->addWidget(save);
	saveRow->addWidget(m_settingsSaved, 1);

	auto *help = new QLabel(T("Settings.Help"), inner);
	help->setWordWrap(true);
	help->setTextFormat(Qt::RichText);

	auto *channelForm = new QFormLayout;
	channelForm->addRow(T("Settings.Channel"), m_channel);

	auto *layout = new QVBoxLayout(inner);
	layout->setContentsMargins(6, 8, 6, 6);
	layout->addLayout(channelForm);
	layout->addWidget(rules);
	if (web)
		layout->addWidget(web);
	if (updates)
		layout->addWidget(updates);
	layout->addLayout(saveRow);
	layout->addSpacing(8);
	layout->addWidget(help);
	layout->addStretch(1);

	auto *scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidget(inner);
	return scroll;
}

void Dock::loadSettings()
{
	if (!m_store)
		return;
	const Settings &c = m_store->settings();
	m_channel->setText(c.channel);
	m_perUser->setValue(c.perUser);
	m_maxQueue->setValue(c.maxQueue);
	m_listSeconds->setValue(c.listSeconds);
	m_offList->setChecked(c.allowOffList);
	if (m_webEnabled)
		m_webEnabled->setChecked(c.webEnabled);
	if (m_autoUpdate) {
		const QSignalBlocker block(m_autoUpdate);
		m_autoUpdate->setChecked(c.autoUpdate);
	}
}

void Dock::saveSettings()
{
	if (!m_store)
		return;
	const QString channel = TwitchChat::cleanChannel(m_channel->text());
	if (!m_channel->text().trimmed().isEmpty() && channel.isEmpty()) {
		m_settingsSaved->setText(T("Settings.BadChannel"));
		return;
	}
	Settings c = m_store->settings();
	c.channel = channel;
	c.perUser = m_perUser->value();
	c.maxQueue = m_maxQueue->value();
	c.listSeconds = m_listSeconds->value();
	c.allowOffList = m_offList->isChecked();
	// Pagina web: al activarla se genera la clave de este equipo; al desactivarla (o cambiar de
	// canal) se borra de la web la lista que habia publicada.
	const Settings previous = m_store->settings();
	if (m_webEnabled) {
		c.webEnabled = m_webEnabled->isChecked();
		if (c.webEnabled && c.webKey.size() < 32)
			c.webKey = Publisher::newKey();
	}
	const bool wasPublishing = previous.webEnabled && !previous.channel.isEmpty() && !previous.webKey.isEmpty();
	if (m_publisher && wasPublishing && (!c.webEnabled || c.channel != previous.channel))
		m_publisher->unpublish(previous.channel, previous.webKey);
	m_store->setSettings(c);
	m_channel->setText(c.channel);
	m_settingsSaved->setText(T("Settings.Saved"));
	QTimer::singleShot(4000, m_settingsSaved, [label = m_settingsSaved]() { label->clear(); });
}

// Publica o retira la lista de la web al instante. Al activarla se genera la clave de este
// equipo; al desactivarla se borra de la web lo que hubiera publicado.
void Dock::setWebEnabled(bool on)
{
	if (!m_store)
		return;
	Settings c = m_store->settings();
	if (c.webEnabled != on) {
		const Settings previous = c;
		c.webEnabled = on;
		if (on && c.webKey.size() < 32)
			c.webKey = Publisher::newKey();
		if (!on && m_publisher && !previous.channel.isEmpty() && !previous.webKey.isEmpty())
			m_publisher->unpublish(previous.channel, previous.webKey);
		m_store->setSettings(c);
	}
	if (m_webEnabled) {
		const QSignalBlocker block(m_webEnabled);
		m_webEnabled->setChecked(on);
	}
	refreshWebStatus();
}

// Boton de la fila de la pagina web: publica si hacia falta y copia el enlace.
void Dock::webTopClicked()
{
	if (!m_store || !m_publisher)
		return;
	if (m_store->settings().channel.isEmpty()) {
		// sin canal no hay direccion: se lleva al usuario a escribirlo
		m_tabs->setCurrentIndex(m_tabs->count() - 1);
		m_channel->setFocus();
		m_settingsSaved->setText(T("Web.Status.NoChannel"));
		return;
	}
	if (!m_store->settings().webEnabled)
		setWebEnabled(true);
	QGuiApplication::clipboard()->setText(m_publisher->pageUrl());
	m_webCopied = true;
	refreshWebStatus();
	QTimer::singleShot(2200, this, [this]() {
		m_webCopied = false;
		refreshWebStatus();
	});
}

// ---------------------------------------------------------------- refrescos

void Dock::refresh()
{
	if (!m_store)
		return;
	{
		const QSignalBlocker block(m_requestsToggle);
		const bool open = m_store->settings().requestsOpen;
		m_requestsToggle->setChecked(open);
		m_requestsToggle->setText(open ? T("Dock.RequestsOpen") : T("Dock.RequestsClosed"));
		m_requestsToggle->setToolTip(T("Dock.Requests.Tip"));
	}
	for (int i = 0; i < 3; i++) { // tambien cambian con los atajos de teclado
		const QSignalBlocker block(m_barSection[i]);
		m_barSection[i]->setChecked(m_store->barSection(i));
	}
	refreshNowPlaying();
	refreshQueue();
	refreshSongs();
	refreshHistory();
	m_tabs->setTabText(0, m_store->queue().isEmpty() ? T("Tab.Queue")
							 : QStringLiteral("%1 (%2)").arg(T("Tab.Queue")).arg(m_store->queue().size()));
}

void Dock::refreshNowPlaying()
{
	const QueueItem &p = m_store->playing();
	if (p.valid()) {
		m_npTitle->setText(p.title);
		QStringList sub;
		if (!p.artist.isEmpty())
			sub << p.artist;
		const QStringList by = p.requesters();
		if (!by.isEmpty())
			sub << T("Overlay.RequestedBy").arg(by.join(QStringLiteral(", ")));
		m_npSub->setText(sub.join(QStringLiteral("  ·  ")));
		m_npSub->setVisible(!sub.isEmpty());
	} else {
		m_npTitle->setText(T("Dock.NothingPlaying"));
		m_npSub->setText(m_store->queue().isEmpty() ? T("Dock.NothingPlaying.Hint") : T("Dock.NothingPlaying.Queue"));
		m_npSub->setVisible(true);
	}
	m_npTitle->setEnabled(p.valid());
	m_btnFinish->setEnabled(p.valid());
	m_btnSkip->setEnabled(p.valid());
	m_btnNext->setEnabled(p.valid() || !m_store->queue().isEmpty());
}

void Dock::refreshQueue()
{
	const int keep = selectedQueueId();
	const QSignalBlocker block(m_queue);
	const QList<QueueItem> &queue = m_store->queue();
	m_queue->setRowCount(int(queue.size()));
	int selectRow = -1;
	for (int i = 0; i < queue.size(); i++) {
		const QueueItem &q = queue[i];
		m_queue->setItem(i, 0, textItem(QString::number(i + 1), q.id));
		m_queue->setItem(i, 1, textItem(q.display(), q.id));
		m_queue->setItem(i, 2, textItem(q.requesters().join(QStringLiteral(", ")), q.id));
		if (q.id == keep)
			selectRow = i;
	}
	if (selectRow >= 0)
		m_queue->selectRow(selectRow);
	else
		m_queue->clearSelection();
	const bool any = selectRow >= 0;
	m_btnPlayQueue->setEnabled(any);
	m_btnUp->setEnabled(any);
	m_btnDown->setEnabled(any);
	m_btnRemoveQueue->setEnabled(any);
	m_btnClearQueue->setEnabled(!queue.isEmpty());
}

void Dock::refreshSongs()
{
	if (!m_store)
		return;
	// categorias del desplegable
	{
		const QSignalBlocker block(m_category);
		const QString current = m_category->currentIndex() > 0 ? m_category->currentText() : QString();
		m_category->clear();
		m_category->addItem(T("Songs.AllCategories"));
		m_category->addItems(m_store->categories());
		const int idx = current.isEmpty() ? 0 : m_category->findText(current);
		m_category->setCurrentIndex(idx < 0 ? 0 : idx);
	}
	const QString category = m_category->currentIndex() > 0 ? m_category->currentText() : QString();

	const QList<int> keep = selectedSongIds();
	const QList<Song> &songs = m_store->songs();
	const QList<int> matches = searchSongs(songs, m_search->text());

	const QSignalBlocker block(m_songs);
	m_songs->setSortingEnabled(false);
	m_songs->clearContents();
	m_songs->setRowCount(0);
	int row = 0;
	for (int index : matches) {
		const Song &s = songs[index];
		if (!category.isEmpty() && !s.categories.contains(category, Qt::CaseInsensitive))
			continue;
		m_songs->insertRow(row);
		m_songs->setItem(row, 0, new SortItem(QString::number(s.id), s.id, s.id));
		m_songs->setItem(row, 1, textItem(s.title, s.id));
		m_songs->setItem(row, 2, textItem(s.artist, s.id));
		m_songs->setItem(row, 3, textItem(s.categories.join(QStringLiteral(", ")), s.id));
		m_songs->setItem(row, 4, new SortItem(QString::number(s.timesPlayed), s.timesPlayed, s.id));

		// el resto de datos, al pasar el raton
		QStringList tip;
		tip << QStringLiteral("%1. %2").arg(s.id).arg(s.display());
		if (!s.categories.isEmpty())
			tip << s.categories.join(QStringLiteral(", "));
		tip << T("Songs.Tip.Played").arg(s.timesPlayed).arg(shortDate(s.lastPlayed));
		if (!s.note.isEmpty())
			tip << s.note;
		if (!s.active) // desactivada: el publico no la ve ni la puede pedir
			tip << T("Songs.Inactive");
		const QString tooltip = plainTip(tip);
		for (int c = 0; c < 5; c++) {
			QTableWidgetItem *item = m_songs->item(row, c);
			item->setToolTip(tooltip);
			if (!s.active)
				item->setForeground(palette().brush(QPalette::Disabled, QPalette::Text));
		}
		row++;
	}
	m_songs->setSortingEnabled(true);
	for (int r = 0; r < m_songs->rowCount(); r++)
		if (keep.contains(m_songs->item(r, 0)->data(kIdRole).toInt()))
			m_songs->selectionModel()->select(m_songs->model()->index(r, 0),
							  QItemSelectionModel::Select | QItemSelectionModel::Rows);

	const int n = int(selectedSongIds().size());
	m_btnPlaySong->setEnabled(n == 1);
	m_btnQueueSong->setEnabled(n >= 1);
	m_btnEdit->setEnabled(n == 1);
	m_btnDelete->setEnabled(n >= 1);
	m_songCount->setText(songs.isEmpty() ? T("Songs.EmptyHint")
					     : (row == songs.size() ? T("Songs.Count").arg(songs.size())
								    : T("Songs.CountFiltered").arg(row).arg(songs.size())));
	m_tabs->setTabText(1, songs.isEmpty() ? T("Tab.Songs")
					      : QStringLiteral("%1 (%2)").arg(T("Tab.Songs")).arg(songs.size()));
}

void Dock::refreshHistory()
{
	const QList<HistoryItem> &history = m_store->history();
	m_history->setRowCount(int(history.size()));
	for (int i = 0; i < history.size(); i++) {
		const HistoryItem &h = history[i];
		const QDateTime local = h.playedAt.toLocalTime();
		const QString when = local.date() == QDate::currentDate()
					     ? QLocale().toString(local.time(), QLocale::ShortFormat)
					     : QLocale().toString(local, QLocale::ShortFormat);
		const QString song =
			h.artist.isEmpty() ? h.title : h.title + QStringLiteral(" — ") + h.artist;
		m_history->setItem(i, 0, textItem(when));
		m_history->setItem(i, 1, textItem(song));
		m_history->setItem(i, 2, textItem(h.requesters.join(QStringLiteral(", "))));
	}
}

void Dock::chooseBanner()
{
	if (!m_publisher || !m_store || m_publisher->bannerPath().isEmpty())
		return;
	const QString file = QFileDialog::getOpenFileName(this, T("Web.Banner.Dialog"), QString(),
							  QStringLiteral("%1 (*.png *.jpg *.jpeg *.webp *.bmp *.gif)").arg(T("Web.Banner.Images")));
	if (file.isEmpty())
		return;
	const QByteArray jpeg = Publisher::prepareBanner(QImage(file));
	QFile out(m_publisher->bannerPath());
	if (jpeg.isEmpty() || !out.open(QIODevice::WriteOnly) || out.write(jpeg) != jpeg.size()) {
		QMessageBox::warning(this, T("Web.Banner"), T("Web.Banner.Invalid"));
		return;
	}
	out.close();
	Settings c = m_store->settings();
	c.webBanner = Publisher::bannerHash(jpeg);
	m_store->setSettings(c); // se aplica al momento y se sube sola
	refreshWebStatus();
}

void Dock::removeBanner()
{
	if (!m_publisher || !m_store)
		return;
	QFile::remove(m_publisher->bannerPath());
	Settings c = m_store->settings();
	c.webBanner.clear();
	m_store->setSettings(c);
	refreshWebStatus();
}

void Dock::refreshWebStatus()
{
	if (!m_publisher || !m_webStatus || !m_store)
		return;
	const Settings &c = m_store->settings();
	const QString url = m_publisher->pageUrl();
	const bool on = c.webEnabled && !url.isEmpty();
	m_webLink->setVisible(on);
	m_webCopy->setVisible(on);
	if (on)
		m_webLink->setText(QStringLiteral("<a href=\"%1\">%2</a>").arg(url.toHtmlEscaped(), url.toHtmlEscaped()));

	QString text;
	if (!c.webEnabled) {
		text = T("Web.Status.Off");
	} else if (c.channel.isEmpty()) {
		text = T("Web.Status.NoChannel");
	} else {
		switch (m_publisher->state()) {
		case Publisher::State::Off:
		case Publisher::State::Pending:
			text = T("Web.Status.Pending");
			break;
		case Publisher::State::Published:
			text = T("Web.Status.Published").arg(QLocale().toString(m_publisher->lastPublished().time(), QLocale::ShortFormat));
			break;
		case Publisher::State::Error:
			if (m_publisher->message() == QLatin1String("taken"))
				text = T("Web.Status.Taken").arg(c.channel);
			else if (m_publisher->message() == QLatin1String("offline"))
				text = T("Web.Status.Offline");
			else
				text = T("Web.Status.Error").arg(m_publisher->message());
			break;
		}
	}
	m_webStatus->setText(text);

	// banner: vista previa de la imagen propia, o aviso de que se usa el automatico
	if (m_bannerInfo) {
		QImage banner;
		if (!c.webBanner.isEmpty())
			banner.load(m_publisher->bannerPath());
		QString info = banner.isNull() ? T("Web.Banner.Auto") : T("Web.Banner.Custom").arg(banner.width()).arg(banner.height());
		// estado de la subida, para saber si la pagina ya lo muestra
		const bool live = c.webEnabled && !c.channel.isEmpty();
		if (!m_publisher->bannerMessage().isEmpty())
			info += QLatin1Char('\n') + T("Web.Banner.Error").arg(m_publisher->bannerMessage());
		else if (live && !banner.isNull())
			info += QLatin1Char('\n') + (m_publisher->bannerUpToDate() ? T("Web.Banner.Sent")
						     : m_publisher->state() == Publisher::State::Error ? T("Web.Banner.Waiting")
												  : T("Web.Banner.Sending"));
		else if (!live && !banner.isNull())
			info += QLatin1Char('\n') + T("Web.Banner.NotPublished");
		m_bannerInfo->setText(info);
		m_bannerRemove->setVisible(!banner.isNull());
		m_bannerPreview->setVisible(!banner.isNull());
		if (!banner.isNull())
			m_bannerPreview->setPixmap(QPixmap::fromImage(banner.scaledToWidth(260, Qt::SmoothTransformation)));
	}

	// fila de arriba: estado en una linea y el boton que toca en cada momento
	if (!m_webTop)
		return;
	QString color = QStringLiteral("#888888"), line;
	const QString link = QStringLiteral("<a href=\"%1\">%2</a>").arg(url.toHtmlEscaped(), m_publisher->pageLabel().toHtmlEscaped());
	if (!c.webEnabled || c.channel.isEmpty()) {
		line = T("Web.Top.Off").toHtmlEscaped();
	} else {
		switch (m_publisher->state()) {
		case Publisher::State::Off:
		case Publisher::State::Pending:
			color = QStringLiteral("#e3b341");
			line = T("Web.Status.Pending").toHtmlEscaped();
			break;
		case Publisher::State::Published:
			color = QStringLiteral("#3fb950");
			line = link;
			break;
		case Publisher::State::Error:
			color = QStringLiteral("#f85149");
			line = text.toHtmlEscaped();
			break;
		}
	}
	m_webTopLabel->setText(QStringLiteral("<span style=\"color:%1\">\u25cf</span> %2").arg(color, line));
	m_webTopLabel->setToolTip(on ? text + QStringLiteral("\n") + url : T("Web.Top.Publish.Tip"));
	m_webTopButton->setText(m_webCopied ? T("Web.Copied") : on ? T("Web.Copy") : T("Web.Top.Publish"));
	m_webTopButton->setToolTip(on ? T("Web.Copy.Tip") : T("Web.Top.Publish.Tip"));
}

void Dock::showUpdateDialog()
{
	if (!m_updater)
		return;
	if (m_updateDialog) {
		m_updateDialog->raise();
		m_updateDialog->activateWindow();
		return;
	}
	auto *dialog = new QDialog(window());
	m_updateDialog = dialog;
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setWindowTitle(T("UpdateDialog.Title"));
	dialog->resize(520, 240);
	auto *heading = new QLabel(dialog);
	heading->setTextFormat(Qt::RichText);
	auto *status = new QLabel(dialog);
	status->setTextFormat(Qt::RichText);
	status->setWordWrap(true);
	status->setMinimumHeight(70);
	auto *autoBox = new QCheckBox(T("Update.Auto"), dialog);
	autoBox->setChecked(m_store && m_store->settings().autoUpdate);
	connect(autoBox, &QCheckBox::toggled, this, [this](bool on) {
		if (m_autoUpdate)
			m_autoUpdate->setChecked(on); // misma casilla que en Ajustes
	});
	auto *buttons = new QDialogButtonBox(dialog);
	QPushButton *check = buttons->addButton(T("Update.CheckNow"), QDialogButtonBox::ActionRole);
	QPushButton *install = buttons->addButton(T("Update.Install"), QDialogButtonBox::ActionRole);
	QPushButton *notes = buttons->addButton(T("WhatsNew.Button"), QDialogButtonBox::HelpRole);
	QPushButton *close = buttons->addButton(T("WhatsNew.Ok"), QDialogButtonBox::RejectRole);
	install->setDefault(true);
	connect(close, &QPushButton::clicked, dialog, &QDialog::close);
	connect(notes, &QPushButton::clicked, this, [this]() { showWhatsNew(false); });
	connect(check, &QPushButton::clicked, this, [this]() {
		if (m_updater)
			m_updater->check();
	});
	connect(install, &QPushButton::clicked, this, [this]() {
		if (!m_updater)
			return;
		if (m_updater->canInstall() && !m_updater->latest().assetUrl.isEmpty())
			m_updater->install();
		else if (!m_updater->latest().pageUrl.isEmpty())
			QDesktopServices::openUrl(QUrl(m_updater->latest().pageUrl));
	});
	const auto refresh = [this, heading, status, check, install]() {
		if (!m_updater)
			return;
		const Updater *u = m_updater;
		const QString have = u->currentVersion().toHtmlEscaped();
		const QString next = u->latest().version.toHtmlEscaped();
		const bool canRun = u->canInstall() && !u->latest().assetUrl.isEmpty();
		heading->setText(QStringLiteral("<b style=\"font-size:14pt\">AC Songlist %1</b>").arg(have));
		QString text, color = QStringLiteral("#58a6ff");
		bool showInstall = false;
		switch (u->state()) {
		case Updater::State::Idle:
		case Updater::State::Checking:
			text = T("UpdateDialog.Checking");
			break;
		case Updater::State::UpToDate:
			color = QStringLiteral("#3fb950");
			text = T("UpdateDialog.UpToDate").arg(have);
			break;
		case Updater::State::Available:
			text = T("UpdateDialog.Available").arg(next, have);
			if (!canRun)
				text += QStringLiteral("<br>") + T("Update.ManualOnly").toHtmlEscaped();
			showInstall = true;
			break;
		case Updater::State::Installing:
			text = T("UpdateDialog.Installing").arg(next);
			break;
		case Updater::State::Installed:
			color = QStringLiteral("#3fb950");
			text = T("UpdateDialog.Installed").arg(u->installedVersion().toHtmlEscaped());
			break;
		case Updater::State::Error:
			color = QStringLiteral("#f85149");
			text = T("UpdateDialog.Error").arg(u->message().toHtmlEscaped());
			showInstall = !next.isEmpty();
			break;
		}
		if (!u->enabled()) {
			color = QStringLiteral("#888888");
			text = T("UpdateDialog.Disabled");
		}
		status->setText(QStringLiteral("<span style=\"color:%1\">\u25cf</span> %2").arg(color, text));
		install->setVisible(showInstall);
		install->setText(canRun ? T("Update.Install") : T("Update.Download"));
		check->setEnabled(u->enabled() && u->state() != Updater::State::Checking && u->state() != Updater::State::Installing);
	};
	connect(m_updater, &Updater::stateChanged, dialog, refresh);
	auto *layout = new QVBoxLayout(dialog);
	layout->addWidget(heading);
	layout->addWidget(status, 1);
	layout->addWidget(autoBox);
	layout->addWidget(buttons);
	refresh();
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
	// al abrirla se busca en el momento (si no se esta ya buscando o instalando)
	if (m_updater->enabled() && m_updater->state() != Updater::State::Installing && m_updater->state() != Updater::State::Installed)
		m_updater->check();
}

void Dock::showWhatsNew(bool onlyIfNew)
{
	if (!m_store)
		return;
	const QString current = QStringLiteral(ACSL_VERSION);
	const QString lastSeen = m_store->settings().lastSeenVersion;
	if (onlyIfNew && lastSeen == current)
		return;
	QString text;
	if (char *path = obs_module_file("novedades.txt")) {
		QFile file(QString::fromUtf8(path));
		if (file.open(QIODevice::ReadOnly))
			text = QString::fromUtf8(file.readAll());
		bfree(path);
	}
	// automatica: lo nuevo desde la ultima que se vio; con el boton: las ultimas versiones
	const QList<ChangelogEntry> entries = changesSince(parseChangelog(text), onlyIfNew ? lastSeen : QStringLiteral("0"), current, 3);
	m_store->setLastSeenVersion(current);
	if (entries.isEmpty())
		return;

	QString html;
	for (const ChangelogEntry &e : entries) {
		html += QStringLiteral("<h3 style=\"margin-bottom:4px\">%1</h3><ul style=\"margin-top:0\">").arg(T("WhatsNew.Version").arg(e.version).toHtmlEscaped());
		for (const QString &item : e.items)
			html += QStringLiteral("<li style=\"margin-bottom:6px\">%1</li>").arg(item.toHtmlEscaped());
		html += QStringLiteral("</ul>");
	}
	auto *dialog = new QDialog(window());
	dialog->setAttribute(Qt::WA_DeleteOnClose);
	dialog->setModal(true);
	dialog->setWindowTitle(T("WhatsNew.Title").arg(current));
	dialog->resize(560, 460);
	auto *heading = new QLabel(QStringLiteral("<b style=\"font-size:15pt\">%1</b><br>%2")
					   .arg(T("WhatsNew.Heading").arg(current).toHtmlEscaped(), T("WhatsNew.Intro").toHtmlEscaped()),
				   dialog);
	heading->setTextFormat(Qt::RichText);
	heading->setWordWrap(true);
	auto *body = new QLabel(html, dialog);
	body->setTextFormat(Qt::RichText);
	body->setWordWrap(true);
	body->setAlignment(Qt::AlignTop | Qt::AlignLeft);
	auto *scroll = new QScrollArea(dialog);
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setWidget(body);
	auto *buttons = new QDialogButtonBox(dialog);
	QPushButton *github = buttons->addButton(T("WhatsNew.GitHub"), QDialogButtonBox::HelpRole);
	QPushButton *ok = buttons->addButton(T("WhatsNew.Ok"), QDialogButtonBox::AcceptRole);
	ok->setDefault(true);
	connect(github, &QPushButton::clicked, dialog, [current]() {
		QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/alejox/ac-songlist/releases/tag/v") + current));
	});
	connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
	auto *layout = new QVBoxLayout(dialog);
	layout->addWidget(heading);
	layout->addWidget(scroll, 1);
	layout->addWidget(buttons);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
	blog(LOG_INFO, "[ac-songlist] novedades de la version %s mostradas", ACSL_VERSION);
}

void Dock::refreshUpdate()
{
	if (!m_updater || !m_updateRow)
		return;
	const Updater *u = m_updater;
	const QString version = u->latest().version;
	const bool canRun = u->canInstall() && !u->latest().assetUrl.isEmpty();

	// aviso de arriba
	QString line, buttonText;
	switch (u->state()) {
	case Updater::State::Available:
		line = T("Update.Top.Available").arg(version.toHtmlEscaped());
		buttonText = canRun ? T("Update.Install") : T("Update.Download");
		break;
	case Updater::State::Installing:
		line = T("Update.Top.Installing").arg(version.toHtmlEscaped());
		break;
	case Updater::State::Installed:
		line = T("Update.Top.Installed").arg(u->installedVersion().toHtmlEscaped());
		buttonText = T("Update.Notes");
		break;
	case Updater::State::Error:
		if (!version.isEmpty()) { // fallo al instalar: se ofrece reintentar o bajarla a mano
			line = T("Update.Top.Failed").arg(version.toHtmlEscaped(), u->message().toHtmlEscaped());
			buttonText = canRun ? T("Update.Retry") : T("Update.Download");
		}
		break;
	default:
		break;
	}
	const QString color = u->state() == Updater::State::Installed ? QStringLiteral("#3fb950")
			      : u->state() == Updater::State::Error   ? QStringLiteral("#f85149")
								      : QStringLiteral("#58a6ff");
	m_updateRow->setVisible(!line.isEmpty());
	m_updateLabel->setText(QStringLiteral("<span style=\"color:%1\">\u25cf</span> %2").arg(color, line));
	m_updateButton->setVisible(!buttonText.isEmpty());
	m_updateButton->setText(buttonText);

	// seccion de Ajustes
	if (!m_updateStatus)
		return;
	QString status = T("Update.Current").arg(u->currentVersion());
	switch (u->state()) {
	case Updater::State::Checking:
		status += QStringLiteral(" · ") + T("Update.Status.Checking");
		break;
	case Updater::State::UpToDate:
		status += QStringLiteral(" · ") + T("Update.Status.UpToDate");
		break;
	case Updater::State::Available:
		status += QStringLiteral(" · ") + T("Update.Status.Available").arg(version);
		break;
	case Updater::State::Installing:
		status += QStringLiteral(" · ") + T("Update.Status.Installing").arg(version);
		break;
	case Updater::State::Installed:
		status += QStringLiteral(" · ") + T("Update.Status.Installed").arg(u->installedVersion());
		break;
	case Updater::State::Error:
		status += QStringLiteral(" · ") + u->message();
		break;
	case Updater::State::Idle:
		break;
	}
	if (u->lastCheck().isValid())
		status += QStringLiteral("\n") + T("Update.LastCheck").arg(QLocale().toString(u->lastCheck().time(), QLocale::ShortFormat));
	if (!u->canInstall())
		status += QStringLiteral("\n") + T("Update.ManualOnly");
	if (!u->enabled())
		status = T("Update.Current").arg(u->currentVersion());
	m_updateStatus->setText(status);
	m_updateCheck->setEnabled(u->enabled() && u->state() != Updater::State::Checking && u->state() != Updater::State::Installing);
}

void Dock::refreshChatStatus()
{
	if (!m_chat)
		return;
	QString color, text;
	switch (m_chat->state()) {
	case TwitchChat::State::Off:
		color = QStringLiteral("#888888");
		text = T("Chat.Status.Off");
		break;
	case TwitchChat::State::Connecting:
		color = QStringLiteral("#e0a800");
		text = T("Chat.Status.Connecting").arg(m_chat->channel());
		break;
	case TwitchChat::State::Retrying:
		color = QStringLiteral("#e05555");
		text = T("Chat.Status.Retrying").arg(m_chat->channel());
		break;
	case TwitchChat::State::Connected:
		color = QStringLiteral("#3fb950");
		text = T("Chat.Status.ReadOnly").arg(m_chat->channel());
		break;
	}
	m_chatStatus->setText(QStringLiteral("<span style='color:%1'>●</span> %2").arg(color, text.toHtmlEscaped()));
	m_chatStatus->setToolTip(text);
}

} // namespace acsl

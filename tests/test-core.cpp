// Pruebas del nucleo: busqueda, pedidos, cola, comandos de chat, CSV y chat IRC.
#include "chat/chat-link.hpp"
#include "chat/twitch-chat.hpp"
#include "core/bot.hpp"
#include "core/csv.hpp"
#include "core/matcher.hpp"
#include "core/store.hpp"
#include "web/publisher.hpp"
#include "update/changelog.hpp"
#include "update/updater.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QImage>
#include <QProcess>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <cstdio>
#include <functional>

#include <mutex>

#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <mutex>
#include <thread>
#endif

using namespace acsl;

static int g_failed = 0, g_run = 0;
#define CHECK(cond)                                                              \
	do {                                                                     \
		g_run++;                                                         \
		if (!(cond)) {                                                   \
			g_failed++;                                              \
			std::printf("FALLO %s:%d  %s\n", __FILE__, __LINE__, #cond); \
		}                                                                \
	} while (0)
#define CHECK_EQ(a, b)                                                                                   \
	do {                                                                                             \
		g_run++;                                                                                 \
		if (!((a) == (b))) {                                                                     \
			g_failed++;                                                                      \
			std::printf("FALLO %s:%d  %s == %s\n   obtuve:   %s\n   esperaba: %s\n", __FILE__, __LINE__, #a, #b, \
				    qPrintable(QVariant(a).toString()), qPrintable(QVariant(b).toString())); \
		}                                                                                        \
	} while (0)

static void fill(Store &s)
{
	s.addSong("Dancing Queen", "ABBA", {"Pop"});              // 1
	s.addSong("Gimme Gimme Gimme", "ABBA", {"Pop"});          // 2
	s.addSong("Take On Me", "A-HA", {"Rock"});                // 3
	s.addSong(QStringLiteral("Sof\u00eda"), QStringLiteral("\u00c1lvaro Soler")); // 4
	s.addSong("Mi Corazón Encantado", "Dragon Ball GT", {"Anime"}); // 5
	s.addSong("Can't Help Falling In Love", "Elvis Presley"); // 6
	s.addSong("Perfect", "Ed Sheeran");                       // 7
	s.addSong("The Scientist", "Coldplay");                   // 8
	s.addSong("1979", "The Smashing Pumpkins");               // 9
	s.addSong("Love Again", "Dua Lipa");                      // 10
}

static QString titleOf(Store &s, const QString &q)
{
	const int i = findBestSong(s.songs(), q);
	return i < 0 ? QString("<nada>") : s.songs()[i].title;
}

static void testMatcher()
{
	Store s;
	fill(s);
	CHECK_EQ(normalizeText(QStringLiteral("  Sof\u00cdA,  \u00c1lvaro! ")), QString("sofia alvaro"));
	CHECK_EQ(normalizeText("Can't Help"), QString("cant help"));
	CHECK_EQ(titleOf(s, "dancing queen"), QString("Dancing Queen"));
	CHECK_EQ(titleOf(s, "DANCING"), QString("Dancing Queen"));
	CHECK_EQ(titleOf(s, "sofia"), QStringLiteral("Sof\u00eda"));
	CHECK_EQ(titleOf(s, "corazon encantado"), QString("Mi Corazón Encantado"));
	CHECK_EQ(titleOf(s, "abba gimme"), QString("Gimme Gimme Gimme"));
	CHECK_EQ(titleOf(s, "cant help falling in love"), QString("Can't Help Falling In Love"));
	CHECK_EQ(titleOf(s, "take on me a-ha"), QString("Take On Me"));
	CHECK_EQ(titleOf(s, "scientist coldplay"), QString("The Scientist"));
	CHECK_EQ(titleOf(s, "sientist"), QString("The Scientist")); // errata
	CHECK_EQ(titleOf(s, "perfec"), QString("Perfect"));
	CHECK_EQ(titleOf(s, "dragon ball"), QString("Mi Corazón Encantado")); // por artista
	CHECK_EQ(titleOf(s, "despacito"), QString("<nada>"));
	CHECK_EQ(titleOf(s, "love"), QString("Love Again")); // empieza por "love" > lo contiene
	CHECK_EQ(searchSongs(s.songs(), "abba").size(), 2);
	CHECK_EQ(searchSongs(s.songs(), "anime").size(), 1); // por categoria
	CHECK_EQ(searchSongs(s.songs(), "").size(), 10);
}

static void testRequests()
{
	Store s;
	fill(s);
	Settings c = s.settings();
	c.perUser = 2;
	c.maxQueue = 4;
	s.setSettings(c);

	ReqResult r = s.request("ana", "3", "twitch");
	CHECK(r.status == ReqStatus::Added);
	CHECK_EQ(r.song.title, QString("Take On Me"));
	CHECK_EQ(r.position, 1);

	r = s.request("ana", "#1", "twitch");
	CHECK(r.status == ReqStatus::Added);
	CHECK_EQ(r.position, 2);

	r = s.request("ana", "perfect", "twitch");
	CHECK(r.status == ReqStatus::UserLimit);

	r = s.request("ANA", "take on me", "twitch"); // ya la pidio (sin distinguir mayusculas)
	CHECK(r.status == ReqStatus::Duplicate);

	r = s.request("beto", "take on me", "twitch"); // otro usuario se suma
	CHECK(r.status == ReqStatus::Joined);
	CHECK_EQ(r.position, 1);
	CHECK_EQ(s.queue().size(), 2);
	CHECK_EQ(s.queue()[0].requesters().join(","), QString("ana,beto"));

	r = s.request("beto", "no existe esta", "twitch");
	CHECK(r.status == ReqStatus::NotFound);
	r = s.request("beto", "   ", "twitch");
	CHECK(r.status == ReqStatus::Empty);

	// "1979" es un titulo; el numero 1979 no existe, asi que busca por texto
	r = s.request("caro", "1979", "twitch");
	CHECK(r.status == ReqStatus::Added);
	CHECK_EQ(r.song.artist, QString("The Smashing Pumpkins"));

	r = s.request("dani", "sofia", "twitch");
	CHECK(r.status == ReqStatus::Added);
	r = s.request("eli", "perfect", "twitch");
	CHECK(r.status == ReqStatus::QueueFull);
	r = s.request("", "perfect", "manual", true); // el streamer se salta los limites
	CHECK(r.status == ReqStatus::Added);
	CHECK_EQ(s.queue().size(), 5);

	s.setRequestsOpen(false);
	r = s.request("eli", "love again", "twitch");
	CHECK(r.status == ReqStatus::Closed);
	s.setRequestsOpen(true);

	// cancion desactivada: el publico no la puede pedir
	Song scientist = *s.song(8);
	scientist.active = false;
	s.updateSong(scientist);
	r = s.request("eli", "the scientist", "twitch");
	CHECK(r.status == ReqStatus::NotFound);
	r = s.request("eli", "8", "twitch");
	CHECK(r.status == ReqStatus::NotFound);

	// quitar el ultimo pedido
	QueueItem removed;
	CHECK(s.removeLastRequest("beto", &removed));
	CHECK_EQ(removed.title, QString("Take On Me"));
	CHECK_EQ(s.queue().size(), 5);                              // ana la sigue pidiendo
	CHECK_EQ(s.queue()[0].requesters().join(","), QString("ana"));
	CHECK(s.removeLastRequest("dani"));
	CHECK_EQ(s.queue().size(), 4);                              // nadie mas: sale de la cola
	CHECK(!s.removeLastRequest("nadie"));
}

static void testQueueFlow()
{
	Store s;
	fill(s);
	s.request("ana", "1", "twitch");
	s.request("beto", "2", "twitch");
	s.request("caro", "3", "twitch");
	CHECK(!s.playing().valid());

	CHECK(s.next()); // empieza la primera
	CHECK_EQ(s.playing().title, QString("Dancing Queen"));
	CHECK_EQ(s.queue().size(), 2);
	CHECK_EQ(s.history().size(), 0);

	ReqResult r = s.request("dani", "dancing queen", "twitch");
	CHECK(r.status == ReqStatus::AlreadyPlaying);

	// tocar otra del medio: la actual (pedida) vuelve al principio de la cola
	s.playQueueItem(s.queue()[1].id);
	CHECK_EQ(s.playing().title, QString("Take On Me"));
	CHECK_EQ(s.queue()[0].title, QString("Dancing Queen"));
	CHECK_EQ(s.queue().size(), 2);

	CHECK(s.finishPlaying());
	CHECK(!s.playing().valid());
	CHECK_EQ(s.history().size(), 1);
	CHECK_EQ(s.history()[0].requesters.join(","), QString("caro"));
	CHECK_EQ(s.song(3)->timesPlayed, 1);
	CHECK(s.song(3)->lastPlayed.isValid());
	CHECK(!s.finishPlaying());

	// tocar directo desde la biblioteca, sin pedido
	s.playSong(7);
	CHECK_EQ(s.playing().title, QString("Perfect"));
	CHECK(s.playing().requesters().isEmpty());
	s.playSong(2); // ya estaba pedida por beto: conserva el pedido
	CHECK_EQ(s.playing().requesters().join(","), QString("beto"));
	CHECK_EQ(s.queue().size(), 1); // "Perfect" no vuelve a la cola: nadie la pidio

	s.moveQueueItem(s.queue()[0].id, 5);
	s.skipPlaying();
	CHECK(!s.playing().valid());
	CHECK_EQ(s.song(2)->timesPlayed, 0); // saltada no cuenta
	CHECK(s.next());
	CHECK(!s.next()); // cola vacia: termina la actual y no queda nada
	CHECK(!s.playing().valid());
	CHECK_EQ(s.history().size(), 2);

	// editar una cancion actualiza lo que hay en cola
	s.request("ana", "10", "twitch");
	Song love = *s.song(10);
	love.title = "Love Again (acustico)";
	s.updateSong(love);
	CHECK_EQ(s.queue()[0].title, QString("Love Again (acustico)"));
}

static void testPersistence()
{
	QTemporaryDir dir;
	const QString path = dir.filePath("songlist.json");
	{
		Store s;
		fill(s);
		s.request("ana", "1", "twitch");
		s.request("beto", "5", "twitch");
		s.next();
		s.next();
		Settings c = s.settings();
		c.channel = "micanal";
		c.perUser = 3;
		s.setSettings(c);
		s.setRequestsOpen(false);
		CHECK(s.save(path));
	}
	Store s;
	CHECK(s.load(path));
	CHECK_EQ(s.songs().size(), 10);
	CHECK_EQ(s.playing().title, QString("Mi Corazón Encantado"));
	CHECK_EQ(s.playing().requesters().join(","), QString("beto"));
	CHECK_EQ(s.history().size(), 1);
	CHECK_EQ(s.song(1)->timesPlayed, 1);
	CHECK_EQ(s.settings().channel, QString("micanal"));
	CHECK_EQ(s.settings().perUser, 3);
	CHECK(!s.settings().requestsOpen);
	CHECK_EQ(s.addSong("Nueva", "Alguien"), 11); // los numeros no se reutilizan
	CHECK(!s.load(dir.filePath("no-existe.json")));
}

// Paneles de la barra: se encienden y apagan sueltos, se guardan y no tocan el chat.
static void testBarSections()
{
	QTemporaryDir dir;
	const QString path = dir.filePath("songlist.json");
	{
		Store s;
		CHECK(s.barSection(0) && s.barSection(1) && s.barSection(2)); // de fabrica, los tres encendidos
		int changes = 0, settingsChanges = 0;
		QObject::connect(&s, &Store::changed, [&]() { changes++; });
		QObject::connect(&s, &Store::settingsChanged, [&]() { settingsChanges++; });
		s.setBarSection(1, false);
		CHECK(s.barSection(0) && !s.barSection(1) && s.barSection(2));
		CHECK_EQ(changes, 1);
		s.setBarSection(1, false); // repetir no cambia nada
		CHECK_EQ(changes, 1);
		s.setBarSection(2, false);
		s.setBarSection(0, false);
		s.setBarSection(0, true);
		CHECK_EQ(changes, 4);
		CHECK_EQ(settingsChanges, 0); // no reconecta el chat ni republica la web
		s.setBarSection(7, true); // fuera de rango: se ignora
		s.setBarSection(-1, false);
		CHECK(!s.barSection(7));
		CHECK_EQ(changes, 4);
		// guardar los ajustes generales no pisa las casillas
		Settings c = s.settings();
		c.channel = "micanal";
		s.setSettings(c);
		CHECK(s.barSection(0) && !s.barSection(1) && !s.barSection(2));
		CHECK(s.save(path));
	}
	Store s;
	CHECK(s.load(path));
	CHECK(s.barSection(0) && !s.barSection(1) && !s.barSection(2));

	// un archivo de una version anterior (sin esas claves) arranca con los tres paneles
	QFile old(dir.filePath("viejo.json"));
	CHECK(old.open(QIODevice::WriteOnly));
	old.write("{\"version\":1,\"songs\":[],\"queue\":[],\"history\":[],\"settings\":{\"channel\":\"x\"}}");
	old.close();
	Store o;
	CHECK(o.load(old.fileName()));
	CHECK(o.barSection(0) && o.barSection(1) && o.barSection(2));
}

static void testNumbering()
{
	Store s;
	fill(s); // 1..10
	s.request("ana", "3", "twitch");
	s.request("beto", "5", "twitch");
	s.next(); // suena la 3, queda la 5 en cola
	s.next(); // la 3 va al historial, suena la 5
	s.request("caro", "7", "twitch");

	// borrar solo algunas no reinicia nada: los numeros no se reutilizan
	s.removeSongs({9, 10});
	CHECK_EQ(s.addSong("Otra", "Alguien"), 11);

	// borrar toda la biblioteca: la siguiente vuelve a ser la 1
	QList<int> all;
	for (const Song &song : s.songs())
		all << song.id;
	s.removeSongs(all);
	CHECK_EQ(s.songs().size(), 0);
	// lo que estaba en cola, sonando o en el historial sigue ahi, pero sin numero
	CHECK_EQ(s.playing().title, QString("Mi Corazón Encantado"));
	CHECK_EQ(s.playing().songId, 0);
	CHECK_EQ(s.queue().value(0).songId, 0);
	CHECK_EQ(s.history().value(0).songId, 0);

	int updated = 0;
	CHECK_EQ(s.importSongs(parseSongsCsv("Uno,A\nDos,B\nTres,C\n"), &updated), 3);
	CHECK_EQ(s.songs().value(0).id, 1);
	CHECK_EQ(s.songs().value(2).id, 3);
	// la nueva numero 5... no existe; y la vieja que suena no se confunde con ninguna nueva
	CHECK(s.finishPlaying());
	CHECK_EQ(s.song(1)->timesPlayed, 0);
	CHECK_EQ(s.song(3)->timesPlayed, 0);

	// tambien al cargar un archivo guardado con la biblioteca vacia y el contador alto
	QTemporaryDir dir;
	const QString path = dir.filePath("vacio.json");
	Store empty;
	fill(empty);
	QJsonObject json = empty.toJson();
	json["songs"] = QJsonArray();
	json["nextSongId"] = 201;
	Store loaded;
	loaded.fromJson(json);
	CHECK_EQ(loaded.addSong("Primera", "X"), 1);
}

static void testCsv()
{
	// export de StreamerSonglist
	const QString ssl = "id,title,artist,active,capo,chords,comment,lyrics,tabs,minAmount,bypassRequestLimits,attributeNames,attributeInsertType,createdAt,lastActivation,duration\n"
			    "4628547,Dancing Queen,ABBA,true,,,,,,0,false,Rock|Pop,replace,2024-07-19T15:39:45.953228Z,2024-07-19T15:39:45.953Z,\n"
			    "4628600,\"Hello, Goodbye\",\"The \"\"Beatles\"\"\",false,,,nota,,,0,false,,replace,,,\n";
	QList<Song> songs = parseSongsCsv(ssl);
	CHECK_EQ(songs.size(), 2);
	CHECK_EQ(songs[0].title, QString("Dancing Queen"));
	CHECK_EQ(songs[0].categories.join(","), QString("Rock,Pop"));
	CHECK(songs[0].active);
	CHECK_EQ(songs[1].title, QString("Hello, Goodbye"));
	CHECK_EQ(songs[1].artist, QString("The \"Beatles\""));
	CHECK(!songs[1].active);
	CHECK_EQ(songs[1].note, QString("nota"));

	// Excel en espanol: punto y coma, cabeceras en espanol, BOM
	songs = parseSongsCsv(QStringLiteral("\uFEFFT\u00edtulo;Artista;Categor\u00edas\r\nSof\u00eda;\u00c1lvaro Soler;Pop, Latino\r\n\r\n"));
	CHECK_EQ(songs.size(), 1);
	CHECK_EQ(songs[0].artist, QStringLiteral("\u00c1lvaro Soler"));
	CHECK_EQ(songs[0].categories.join("|"), QString("Pop|Latino"));

	// sin cabeceras y texto plano
	songs = parseSongsCsv("Perfect,Ed Sheeran\nFaded,Alan Walker\n");
	CHECK_EQ(songs.size(), 2);
	CHECK_EQ(songs[1].artist, QString("Alan Walker"));
	songs = parseSongsCsv("Take On Me - A-HA\nHabanera\n");
	CHECK_EQ(songs.size(), 2);
	CHECK_EQ(songs[0].title, QString("Take On Me"));
	CHECK_EQ(songs[0].artist, QString("A-HA"));
	CHECK_EQ(songs[1].title, QString("Habanera"));

	// ida y vuelta, sin duplicar al reimportar
	Store s;
	fill(s);
	const QString csv = songsToCsv(s.songs());
	Store s2;
	int updated = 0;
	CHECK_EQ(s2.importSongs(parseSongsCsv(csv), &updated), 10);
	CHECK_EQ(s2.song(5)->title, QString("Mi Corazón Encantado"));
	CHECK_EQ(s2.song(5)->categories.join(","), QString("Anime"));
	CHECK_EQ(s2.importSongs(parseSongsCsv(csv), &updated), 0);
	CHECK_EQ(updated, 10);
	CHECK_EQ(s2.songs().size(), 10);
}

static void testBot()
{
	Store s;
	fill(s);
	Bot bot(&s, [](const char *key) {
		const QString k = QString::fromLatin1(key);
		if (k == "Chat.Added") return QString("ADDED %1|%2|%3");
		if (k == "Chat.Joined") return QString("JOINED %1|%2|%3");
		if (k == "Chat.Queue") return QString("QUEUE %1: %2");
		if (k == "Chat.Current") return QString("NOW %1");
		if (k == "Chat.CurrentBy") return QString("NOW %1 BY %2");
		if (k == "Chat.Removed") return QString("REMOVED %1|%2");
		if (k == "Chat.List") return QString("LIST %1");
		if (k == "Chat.Mine") return QString("MINE %1: %2");
		if (k == "Chat.UserLimit") return QString("LIMIT %1|%2");
		return k;
	});
	bot.setCooldownMs(0);
	int listShown = 0;
	QObject::connect(&s, &Store::listRequested, [&]() { listShown++; });

	ChatUser ana{"ana", "Ana", false, false};
	ChatUser mod{"moder", "Moder", true, false};

	CHECK_EQ(bot.handle(ana, "hola a todos"), QString());
	CHECK_EQ(bot.handle(ana, "!comandoraro"), QString());
	CHECK_EQ(bot.handle(ana, "!sr"), QString("Chat.Usage"));
	CHECK_EQ(bot.handle(ana, "!sr 1"), QString("ADDED Ana|Dancing Queen \u2014 ABBA|1"));
	CHECK_EQ(bot.handle(ana, "!SR   take on me  "), QString("ADDED Ana|Take On Me \u2014 A-HA|2"));
	CHECK_EQ(bot.handle(ana, "!pedir perfect"), QString("LIMIT Ana|2"));
	CHECK_EQ(bot.handle(mod, "!sr dancing"), QString("JOINED Moder|Dancing Queen \u2014 ABBA|1"));
	CHECK_EQ(bot.handle(ana, "!sr zzzz"), QString("Chat.NotFound"));
	CHECK_EQ(bot.handle(ana, "!lista"), QString("LIST 10"));
	CHECK_EQ(listShown, 1);
	CHECK_EQ(bot.handle(ana, "!cola"), QString("QUEUE 2: 1) Dancing Queen \u2014 ABBA \u00b7 2) Take On Me \u2014 A-HA"));
	CHECK_EQ(bot.handle(ana, "!mipedido"), QString("MINE Ana: 1) Dancing Queen \u2014 ABBA \u00b7 2) Take On Me \u2014 A-HA"));
	CHECK_EQ(bot.handle(ana, "!cancion"), QString("Chat.NoCurrent"));

	// comandos de moderacion: un viewer no puede
	CHECK_EQ(bot.handle(ana, "!cerrar"), QString());
	CHECK(s.settings().requestsOpen);
	CHECK_EQ(bot.handle(ana, "!tocada"), QString());
	CHECK(!s.playing().valid());
	CHECK_EQ(bot.handle(mod, "!tocada"), QString("NOW Dancing Queen \u2014 ABBA"));
	CHECK_EQ(bot.handle(ana, "!song"), QString("NOW Dancing Queen \u2014 ABBA BY Ana, Moder"));
	CHECK_EQ(bot.handle(mod, "!cerrar"), QString("Chat.ClosedNow"));
	CHECK_EQ(bot.handle(ana, "!sr sofia"), QString("Chat.Closed"));
	CHECK_EQ(bot.handle(mod, "!abrir"), QString("Chat.Opened"));
	CHECK_EQ(bot.handle(ana, "!quitar"), QString("REMOVED Ana|Take On Me \u2014 A-HA"));
	CHECK_EQ(bot.handle(ana, "!ws"), QString("Chat.NothingToRemove"));
	CHECK_EQ(bot.handle(ana, "!siguiente"), QString("Chat.QueueEmpty"));

	// antispam de comandos informativos
	Bot slow(&s, [](const char *key) { return QString::fromLatin1(key); });
	slow.setCooldownMs(60000);
	CHECK_EQ(slow.handle(ana, "!cola"), QString("Chat.QueueEmpty"));
	CHECK_EQ(slow.handle(mod, "!cola"), QString());
	CHECK(!slow.handle(ana, "!lista").isEmpty());
	CHECK_EQ(slow.handle(ana, "!lista"), QString());
	CHECK_EQ(listShown, 3); // la lista se muestra aunque no se responda
}

static void testIrc()
{
	ChatUser u;
	QString text;
	CHECK(TwitchChat::parsePrivmsg(
		"@badge-info=;badges=moderator/1,subscriber/6;color=#FF0000;display-name=Juan\\sP;mod=1;user-type=mod "
		":juanp!juanp@juanp.tmi.twitch.tv PRIVMSG #micanal :!sr dancing queen",
		&u, &text));
	CHECK_EQ(u.login, QString("juanp"));
	CHECK_EQ(u.display, QString("Juan P"));
	CHECK(u.moderator);
	CHECK(!u.broadcaster);
	CHECK_EQ(text, QString("!sr dancing queen"));

	CHECK(TwitchChat::parsePrivmsg("@badges=broadcaster/1;display-name=MiCanal :micanal!a@a.tmi.twitch.tv PRIVMSG #micanal :hola : mundo", &u, &text));
	CHECK(u.broadcaster);
	CHECK_EQ(text, QString("hola : mundo"));

	CHECK(TwitchChat::parsePrivmsg(":viewer!v@v.tmi.twitch.tv PRIVMSG #c :\x01" "ACTION !sr 3\x01", &u, &text));
	CHECK_EQ(text, QString("!sr 3"));
	CHECK_EQ(u.name(), QString("viewer"));

	CHECK(!TwitchChat::parsePrivmsg("PING :tmi.twitch.tv", &u, &text));
	CHECK(!TwitchChat::parsePrivmsg(":tmi.twitch.tv 001 justinfan123 :Welcome, GLHF!", &u, &text));
	CHECK(!TwitchChat::parsePrivmsg("@msg-id=x :tmi.twitch.tv NOTICE * :Login authentication failed", &u, &text));

	CHECK_EQ(TwitchChat::cleanChannel(" https://www.twitch.tv/MiCanal?x=1 "), QString("micanal"));
	CHECK_EQ(TwitchChat::cleanChannel("#Mi_Canal"), QString("mi_canal"));
	CHECK_EQ(TwitchChat::cleanChannel("canal con espacios"), QString());
	CHECK_EQ(TwitchChat::cleanChannel("x\r\nJOIN #otro"), QString()); // sin inyeccion de comandos
	CHECK_EQ(TwitchChat::cleanToken("oauth:abcdef1234567890"), QString("abcdef1234567890"));
	CHECK_EQ(TwitchChat::cleanToken("abc\r\nPRIVMSG"), QString());
}

// Espera (procesando eventos de Qt) a que se cumpla la condicion.
static bool waitFor(const std::function<bool()> &condition, int ms = 4000)
{
	QElapsedTimer timer;
	timer.start();
	while (timer.elapsed() < ms) {
		QCoreApplication::processEvents();
		if (condition())
			return true;
		QThread::msleep(2);
	}
	QCoreApplication::processEvents();
	return condition();
}

// ------------------------------------------------------------------ actualizaciones

static bool writeFile(const QString &path, const QByteArray &data)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile f(path);
	return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

static QByteArray readFile(const QString &path)
{
	QFile f(path);
	return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<no existe>");
}

static int countNamed(const QString &dir, const QString &part)
{
	int n = 0;
	QDirIterator it(dir, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
	while (it.hasNext()) {
		it.next();
		if (it.fileName().contains(part))
			n++;
	}
	return n;
}

// Un plugin "instalado": binario, un idioma y un archivo que no viene en el paquete nuevo.
static void fakeInstall(const QString &root)
{
	writeFile(root + "/" + Updater::binaryInPayload(), "binario viejo");
	writeFile(root + "/data/locale/es-ES.ini", "textos viejos");
	writeFile(root + "/sobra.txt", "solo en la version vieja");
}

static void fakePayload(const QString &payload)
{
	writeFile(payload + "/" + Updater::binaryInPayload(), "binario nuevo");
	writeFile(payload + "/data/locale/es-ES.ini", "textos nuevos");
	writeFile(payload + "/data/locale/en-US.ini", "idioma nuevo");
}

// Empaqueta con el mismo tar que usara el plugin (en Windows sale un .zip).
static bool makePackage(const QString &dir, const QString &archive)
{
#ifdef _WIN32
	const QString tar = QDir(qEnvironmentVariable("SystemRoot", "C:/Windows")).filePath("System32/tar.exe");
#else
	const QString tar = QFile::exists("/usr/bin/tar") ? QString("/usr/bin/tar") : QString("/bin/tar");
#endif
	QProcess p;
	p.start(tar, {"-a", "-cf", QDir::toNativeSeparators(archive), "-C", QDir::toNativeSeparators(dir), "."});
	return p.waitForFinished(60000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
}

static QByteArray releaseJson(const QString &tag, const QString &asset, const QString &url, const QByteArray &sha, qint64 size)
{
	QJsonObject a{{"name", asset}, {"browser_download_url", url}, {"size", double(size)}};
	if (!sha.isEmpty())
		a["digest"] = QString("sha256:" + sha);
	const QJsonObject other{{"name", "otro-sistema.zip"}, {"browser_download_url", "https://x.invalid/otro"}, {"digest", "sha256:00"}};
	return QJsonDocument(QJsonObject{{"tag_name", tag}, {"html_url", "https://github.invalid/v"}, {"assets", QJsonArray{other, a}}})
		.toJson(QJsonDocument::Compact);
}

// Novedades: que ensenar despues de actualizar.
static void testChangelog()
{
	const QString text = "# comentario\n## 1.8.0\n- uno\n- dos\n\n## v1.7.2\n- tres\n## 1.7.0\n- cuatro\n## 1.6.0\n## 2.0.0\n- futura\n";
	const QList<ChangelogEntry> all = parseChangelog(text);
	CHECK_EQ(all.size(), 5);
	CHECK_EQ(all[0].version, QString("1.8.0"));
	CHECK_EQ(all[0].items, QStringList({"uno", "dos"}));
	CHECK_EQ(all[1].version, QString("1.7.2")); // la "v" se quita
	CHECK(all[3].items.isEmpty());
	// venia de la 1.7.0: se ensena lo de la 1.7.2 y la 1.8.0, la mas nueva primero
	QList<ChangelogEntry> show = changesSince(all, "1.7.0", "1.8.0");
	CHECK_EQ(show.size(), 2);
	CHECK_EQ(show[0].version, QString("1.8.0"));
	CHECK_EQ(show[1].version, QString("1.7.2"));
	// nunca vio ninguna: solo la actual
	show = changesSince(all, "", "1.8.0");
	CHECK_EQ(show.size(), 1);
	CHECK_EQ(show[0].version, QString("1.8.0"));
	// ya la habia visto: nada
	CHECK(changesSince(all, "1.8.0", "1.8.0").isEmpty());
	// versiones posteriores a la instalada y versiones vacias nunca se ensenan
	show = changesSince(all, "0", "1.8.0");
	CHECK_EQ(show.size(), 3);
	CHECK_EQ(changesSince(all, "0", "1.8.0", 2).size(), 2);
	for (const ChangelogEntry &e : show)
		CHECK(e.version != "2.0.0" && e.version != "1.6.0");
	// el archivo que viaja con el plugin se lee bien y tiene la version actual
	QFile file(QString(ACSL_SOURCE_DIR) + "/data/novedades.txt");
	CHECK(file.open(QIODevice::ReadOnly));
	const QList<ChangelogEntry> real = parseChangelog(QString::fromUtf8(file.readAll()));
	CHECK(!real.isEmpty());
	CHECK_EQ(real.first().version, QString(ACSL_VERSION));
	CHECK(!real.first().items.isEmpty());
}

static void testUpdater()
{
	// versiones
	CHECK(Updater::compareVersions("1.6.1", "1.6.0") > 0);
	CHECK(Updater::compareVersions("v1.10.0", "1.9.9") > 0);
	CHECK(Updater::compareVersions("1.6", "1.6.0") == 0);
	CHECK(Updater::compareVersions("1.6.1", "v1.6.1") == 0);
	CHECK(Updater::compareVersions("1.5.9", "1.6") < 0);
	CHECK(Updater::compareVersions("2.0.0-beta", "1.9.0") > 0);

	// donde esta instalado
	const QString module = "/x/obs/plugins/" + Updater::payloadName() + "/" + Updater::binaryInPayload();
	// (en Windows una ruta que empieza por "/" lleva delante la letra de la unidad)
	CHECK_EQ(Updater::rootForModule(module),
		 QDir::fromNativeSeparators(QFileInfo("/x/obs/plugins/" + Updater::payloadName()).absoluteFilePath()));
	CHECK(Updater::rootForModule("/usr/lib/obs-plugins/ac-songlist.so").isEmpty()); // instalado de otra forma
	CHECK(Updater::rootForModule("").isEmpty());

	// respuesta de GitHub
	const QByteArray sha(64, 'a');
	Updater::Release rel;
	QString error;
	CHECK(Updater::parseRelease(releaseJson("v9.1.0", Updater::assetName(), "https://x.invalid/p", sha, 123), Updater::assetName(), &rel,
				    &error));
	CHECK_EQ(rel.version, QString("9.1.0"));
	CHECK_EQ(rel.assetUrl, QString("https://x.invalid/p"));
	CHECK_EQ(rel.size, qint64(123));
	CHECK_EQ(rel.sha256, sha);
	CHECK_EQ(rel.pageUrl, QString("https://github.invalid/v"));
	CHECK(!Updater::parseRelease(releaseJson("v9.1.0", "otro.zip", "u", sha, 1), Updater::assetName(), &rel, &error));
	CHECK_EQ(rel.version, QString("9.1.0")); // sin paquete para este sistema igual se sabe la version
	CHECK(!Updater::parseRelease(releaseJson("v9.1.0", Updater::assetName(), "u", QByteArray(), 1), Updater::assetName(), &rel, &error));
	CHECK(!Updater::parseRelease("no es json", Updater::assetName(), &rel, &error));

	// cambiar los archivos, de las dos formas
	for (Updater::Swap swap : {Updater::Swap::PerFile, Updater::Swap::WholeFolder}) {
		QTemporaryDir dir;
		const QString root = dir.filePath("plugins/" + Updater::payloadName());
		const QString payload = dir.filePath("nuevo/" + Updater::payloadName());
		fakeInstall(root);
		fakePayload(payload);
		CHECK(Updater::apply(payload, root, swap, &error));
		CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario nuevo"));
		CHECK_EQ(readFile(root + "/data/locale/es-ES.ini"), QByteArray("textos nuevos"));
		CHECK_EQ(readFile(root + "/data/locale/en-US.ini"), QByteArray("idioma nuevo"));
		if (swap == Updater::Swap::PerFile) {
			CHECK(QFileInfo::exists(root + "/sobra.txt")); // archivo por archivo: lo que no viene se queda
			CHECK_EQ(countNamed(root, ".acsl-old"), 2);
		} else {
			CHECK(!QFileInfo::exists(root + "/sobra.txt")); // carpeta entera: queda igual que el paquete
			// lo viejo se aparta fuera de la carpeta de plugins
			CHECK_EQ(readFile(dir.filePath("." + Updater::payloadName() + ".acsl-old/" + Updater::binaryInPayload())),
				 QByteArray("binario viejo"));
		}
		CHECK_EQ(countNamed(root, ".acsl-new"), 0);
		// en la carpeta de plugins no puede quedar otra copia: OBS la cargaria como un segundo plugin
		CHECK_EQ(QDir(dir.filePath("plugins")).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot),
			 QStringList{Updater::payloadName()});
		// una segunda actualizacion en la misma sesion (lo apartado antes sigue ahi)
		writeFile(payload + "/" + Updater::binaryInPayload(), "binario mas nuevo");
		CHECK(Updater::apply(payload, root, swap, &error));
		CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario mas nuevo"));
		// al siguiente arranque se limpia
		Updater::cleanup(root);
		CHECK_EQ(countNamed(root, ".acsl-"), 0);
		CHECK_EQ(countNamed(dir.path(), ".acsl-"), 0);
		CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario mas nuevo"));
	}

	// si no se puede escribir un archivo nuevo, no se toca nada
	{
		QTemporaryDir dir;
		const QString root = dir.filePath("plugins/" + Updater::payloadName());
		const QString payload = dir.filePath("nuevo/" + Updater::payloadName());
		fakeInstall(root);
		fakePayload(payload);
		QDir().mkpath(root + "/data/locale/en-US.ini.acsl-new/bloqueo"); // estorba al escribir ese archivo
		CHECK(!Updater::apply(payload, root, Updater::Swap::PerFile, &error));
		CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario viejo"));
		CHECK_EQ(readFile(root + "/data/locale/es-ES.ini"), QByteArray("textos viejos"));
		CHECK(!QFileInfo::exists(root + "/" + Updater::binaryInPayload() + ".acsl-new"));
		CHECK_EQ(countNamed(root, ".acsl-old"), 0);
	}

	// todo el camino: descargar, comprobar la huella, descomprimir y cambiar
	QTemporaryDir dir;
	const QString pkgDir = dir.filePath("paquete");
	fakePayload(pkgDir + "/" + Updater::payloadName());
	writeFile(pkgDir + "/LEEME.txt", "instrucciones");
	const QString archive = dir.filePath(Updater::assetName());
	CHECK(makePackage(pkgDir, archive));
	const QByteArray package = readFile(archive);
	const QByteArray packageSha = QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
	const QString root = dir.filePath("plugins/" + Updater::payloadName());
	fakeInstall(root);

	int apiCalls = 0, downloads = 0;
	QByteArray served = package;
	QString latestTag = "v9.1.0";
	bool offline = false;
	const auto getter = [&](const QUrl &url, qint64 maxBytes) {
		HttpResult r;
		if (offline) {
			r.error = "sin red";
			return r;
		}
		r.sent = true;
		r.status = 200;
		if (url.toString() == "https://api.invalid/latest") {
			apiCalls++;
			CHECK(maxBytes <= 1024 * 1024);
			r.body = releaseJson(latestTag, Updater::assetName(), "https://dl.invalid/paquete", packageSha, package.size());
		} else if (url.toString() == "https://dl.invalid/paquete") {
			downloads++;
			r.body = served;
		} else {
			r.status = 404;
		}
		return r;
	};

	// un paquete alterado no se instala
	served = package;
	served[served.size() / 2] = char(served[served.size() / 2] ^ 0x55);
	Updater::Release good;
	CHECK(Updater::parseRelease(releaseJson("v9.1.0", Updater::assetName(), "https://dl.invalid/paquete", packageSha, package.size()),
				    Updater::assetName(), &good, &error));
	CHECK(!Updater::downloadAndApply(good, root, getter, Updater::defaultSwap(), &error));
	CHECK(error.contains("no coincide"));
	CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario viejo"));
	served = package;

	{
		// automatico: encuentra la nueva y la instala sola
		const int downloadsBefore = downloads;
		Updater u("1.6.1");
		u.setGetter(getter);
		u.setApiUrl("https://api.invalid/latest");
		u.setInstallRoot(root);
		u.setAutoInstall(true);
		u.check();
		CHECK(waitFor([&]() { return u.state() == Updater::State::Installed || u.state() == Updater::State::Error; }, 30000));
		CHECK(u.state() == Updater::State::Installed);
		CHECK_EQ(u.message(), QString());
		CHECK_EQ(u.installedVersion(), QString("9.1.0"));
		CHECK_EQ(readFile(root + "/" + Updater::binaryInPayload()), QByteArray("binario nuevo"));
		CHECK_EQ(readFile(root + "/data/locale/en-US.ini"), QByteArray("idioma nuevo"));
		CHECK(!QFileInfo::exists(root + "/LEEME.txt")); // solo la carpeta del plugin
		CHECK_EQ(downloads, downloadsBefore + 1);
		// volver a buscar con la misma version publicada no reinstala
		u.check();
		CHECK(waitFor([&]() { return apiCalls == 2 && u.lastCheck().isValid(); }));
		QThread::msleep(50);
		QCoreApplication::processEvents();
		CHECK(u.state() == Updater::State::Installed);
		CHECK_EQ(downloads, downloadsBefore + 1);
	}
	{
		// ya esta al dia
		Updater u("9.1.0");
		u.setGetter(getter);
		u.setApiUrl("https://api.invalid/latest");
		u.setInstallRoot(root);
		u.check();
		CHECK(waitFor([&]() { return u.state() == Updater::State::UpToDate; }));
	}
	{
		// sin automatico: avisa y espera a que lo pidan
		Updater u("1.0.0");
		u.setGetter(getter);
		u.setApiUrl("https://api.invalid/latest");
		u.setInstallRoot(root);
		u.setAutoInstall(false);
		u.check();
		CHECK(waitFor([&]() { return u.state() == Updater::State::Available; }));
		CHECK_EQ(u.latest().version, QString("9.1.0"));
		const int before = downloads;
		u.install();
		CHECK(waitFor([&]() { return u.state() == Updater::State::Installed; }, 30000));
		CHECK_EQ(downloads, before + 1);
	}
	{
		// instalado fuera de la carpeta de plugins: solo avisa
		Updater u("1.0.0");
		u.setGetter(getter);
		u.setApiUrl("https://api.invalid/latest");
		u.setAutoInstall(true);
		u.check();
		CHECK(waitFor([&]() { return u.state() == Updater::State::Available; }));
		CHECK(!u.canInstall());
	}
	{
		// sin conexion
		offline = true;
		Updater u("1.0.0");
		u.setGetter(getter);
		u.setApiUrl("https://api.invalid/latest");
		u.check();
		CHECK(waitFor([&]() { return u.state() == Updater::State::Error; }));
		CHECK(!u.message().isEmpty());
		offline = false;
	}
	{
		// sin direccion: no hace nada
		Updater u("1.0.0");
		u.setGetter(getter);
		CHECK(!u.enabled());
		const int before = apiCalls;
		u.check();
		QCoreApplication::processEvents();
		CHECK(u.state() == Updater::State::Idle);
		CHECK_EQ(apiCalls, before);
	}
}

// Publicacion del catalogo en la web, con un servicio simulado en lugar de la red.
static void testPublisher()
{
	Store s;
	fill(s);
	Song off = *s.song(8);
	off.active = false;
	s.updateSong(off);

	std::mutex mutex;
	QList<QJsonObject> requests;
	QList<QByteArray> authHeaders;
	QList<HttpResult> script; // respuestas preparadas; si se acaban, responde "ok"
	auto reply = [](int status, const char *body) {
		HttpResult r;
		r.sent = status > 0;
		r.status = status;
		r.body = body;
		return r;
	};
	auto count = [&]() {
		std::lock_guard<std::mutex> lock(mutex);
		return int(requests.size());
	};
	auto last = [&]() {
		std::lock_guard<std::mutex> lock(mutex);
		return requests.isEmpty() ? QJsonObject() : requests.last();
	};

	Publisher pub(&s);
	pub.setDelays(20, 60);
	pub.setTransport([&](const QUrl &url, const HttpHeaders &headers, const QByteArray &body) {
		std::lock_guard<std::mutex> lock(mutex);
		QJsonObject o = QJsonDocument::fromJson(body).object();
		o.insert("_path", url.path());
		requests.append(o);
		for (const auto &h : headers)
			if (h.first == "apikey")
				authHeaders.append(h.second);
		return script.isEmpty() ? reply(200, "{\"status\":\"ok\"}") : script.takeFirst();
	});

	// sin servicio configurado no hace nada
	CHECK(!pub.available());
	pub.setEndpoint("https://ejemplo.invalid/", "clave-publica", "https://pagina.invalid/lista/");
	CHECK(!pub.active()); // falta que el usuario lo active
	waitFor([]() { return false; }, 80);
	CHECK_EQ(count(), 0);
	CHECK(pub.state() == Publisher::State::Off);

	// se activa: primer envio con catalogo completo y lo que suena
	Settings c = s.settings();
	c.channel = "micanal";
	c.webEnabled = true;
	c.webKey = Publisher::newKey();
	CHECK_EQ(c.webKey.size(), 64);
	CHECK(c.webKey != Publisher::newKey());
	s.setSettings(c);
	CHECK(pub.active());
	CHECK_EQ(pub.pageUrl(), QString("https://pagina.invalid/lista/micanal")); // direccion corta
	CHECK_EQ(pub.pageLabel(), QString("pagina.invalid/lista/micanal"));
	{
		Publisher other(&s); // una pagina que no es carpeta recibe el canal como parametro
		other.setEndpoint("https://api.invalid", "clave", "https://pagina.invalid/lista.html");
		CHECK_EQ(other.pageUrl(), QString("https://pagina.invalid/lista.html?canal=micanal"));
		other.setEndpoint("https://api.invalid", "clave", "http://pagina.invalid/?x=1");
		CHECK_EQ(other.pageUrl(), QString("http://pagina.invalid/?x=1&canal=micanal"));
		CHECK_EQ(other.pageLabel(), QString("pagina.invalid/?x=1&canal=micanal"));
	}
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Published; }));
	CHECK_EQ(count(), 1);
	QJsonObject r = last();
	CHECK_EQ(r["_path"].toString(), QString("/rest/v1/rpc/publish_catalog"));
	CHECK_EQ(r["p_channel"].toString(), QString("micanal"));
	CHECK_EQ(r["p_key"].toString(), c.webKey);
	CHECK_EQ(r["p_songs"].toArray().size(), 9); // la desactivada no se publica
	CHECK_EQ(r["p_songs"].toArray().at(0).toObject()["t"].toString(), QString("Dancing Queen"));
	CHECK_EQ(r["p_songs"].toArray().at(0).toObject()["c"].toArray().at(0).toString(), QString("Pop"));
	CHECK(r["p_live"].toObject()["open"].toBool());
	CHECK_EQ(authHeaders.value(0), QByteArray("clave-publica"));

	// un pedido: solo viaja lo que cambia (la cola), no el catalogo
	s.request("ana", "3", "twitch");
	CHECK(waitFor([&]() { return count() == 2; }));
	r = last();
	CHECK(!r.contains("p_songs"));
	CHECK_EQ(r["p_live"].toObject()["queue"].toArray().at(0).toObject()["t"].toString(), QString("Take On Me"));
	CHECK_EQ(r["p_live"].toObject()["queue"].toArray().at(0).toObject()["by"].toArray().at(0).toString(), QString("ana"));
	CHECK_EQ(r["p_live"].toObject()["total"].toInt(), 1);

	// empieza a sonar
	s.next();
	CHECK(waitFor([&]() { return count() == 3; }));
	CHECK_EQ(last()["p_live"].toObject()["playing"].toObject()["n"].toInt(), 3);

	// se agrega una cancion: ahora si viaja el catalogo
	s.addSong("Bohemian Rhapsody", "Queen");
	CHECK(waitFor([&]() { return count() == 4; }));
	CHECK_EQ(last()["p_songs"].toArray().size(), 10);
	waitFor([]() { return false; }, 120);
	CHECK_EQ(count(), 4); // sin cambios no hay mas envios

	// "demasiado seguido": reintenta solo
	{
		std::lock_guard<std::mutex> lock(mutex);
		script << reply(200, "{\"status\":\"slow\"}");
	}
	s.setRequestsOpen(false);
	CHECK(waitFor([&]() { return count() == 6; }, 5000));
	CHECK(!last()["p_live"].toObject()["open"].toBool());
	CHECK(pub.state() == Publisher::State::Published);

	// sin conexion: error, y se recupera sin intervencion
	{
		std::lock_guard<std::mutex> lock(mutex);
		HttpResult offline;
		offline.error = "sin red";
		script << offline;
	}
	s.setRequestsOpen(true);
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Error; }));
	CHECK_EQ(pub.message(), QString("offline"));
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Published; }, 5000));
	const int afterRecover = count();

	// otro equipo ya publica ese canal: se detiene, no insiste
	{
		std::lock_guard<std::mutex> lock(mutex);
		// asi responde el servicio real: 401 con el codigo de "permiso denegado"
		script << reply(401, "{\"code\":\"42501\",\"message\":\"este canal ya lo publica otra instalacion\"}");
	}
	s.addSong("Otra mas", "Alguien");
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Error; }));
	CHECK_EQ(pub.message(), QString("taken"));
	s.addSong("Y otra", "Alguien");
	waitFor([]() { return false; }, 200);
	CHECK_EQ(count(), afterRecover + 1);

	// una clave del servicio mal puesta (401 sin ese codigo) es otro error, no "canal ocupado"
	{
		std::lock_guard<std::mutex> lock(mutex);
		script << reply(401, "{\"message\":\"Invalid API key\"}");
	}
	c = s.settings();
	c.webKey = Publisher::newKey();
	s.setSettings(c);
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Error && pub.message() == QString("Invalid API key"); }));

	// cambiar de canal lo desbloquea y vuelve a mandar todo
	c = s.settings();
	c.channel = "otrocanal";
	s.setSettings(c);
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Published; }));
	CHECK_EQ(last()["p_channel"].toString(), QString("otrocanal"));
	CHECK(last().contains("p_songs"));

	// banner propio: se sube aparte, despues de la lista, como imagen JPEG
	{
		QTemporaryDir dir;
		pub.setBannerPath(dir.filePath("banner.jpg"));
		QImage wide(3200, 600, QImage::Format_ARGB32);
		wide.fill(QColor(120, 40, 200, 128));
		const QByteArray jpeg = Publisher::prepareBanner(wide);
		CHECK(!jpeg.isEmpty());
		CHECK(jpeg.size() <= 420000);
		const QImage back = QImage::fromData(jpeg, "JPG");
		CHECK_EQ(back.width(), 1600); // se reduce a lo que se ve en la pagina
		CHECK_EQ(back.height(), 300);
		CHECK_EQ(Publisher::bannerHash(jpeg).size(), 16);
		QFile f(pub.bannerPath());
		CHECK(f.open(QIODevice::WriteOnly));
		f.write(jpeg);
		f.close();
		const int n0 = count();
		c = s.settings();
		c.webBanner = Publisher::bannerHash(jpeg);
		s.setSettings(c);
		CHECK(waitFor([&]() { return last()["_path"].toString() == QString("/rest/v1/rpc/publish_banner"); }));
		CHECK(last()["p_image"].toString().startsWith("data:image/jpeg;base64,"));
		CHECK_EQ(last()["p_channel"].toString(), QString("otrocanal"));
		waitFor([]() { return false; }, 150);
		const int n1 = count();
		CHECK_EQ(n1, n0 + 1); // una vez subido no se repite
		// quitarlo: se pide volver al automatico
		c.webBanner.clear();
		s.setSettings(c);
		CHECK(waitFor([&]() { return count() == n1 + 1; }));
		CHECK(last()["p_image"].isNull());
		// un servicio sin banners lo rechaza: la lista se sigue publicando igual
		{
			std::lock_guard<std::mutex> lock(mutex);
			script << reply(404, "{\"code\":\"PGRST202\",\"message\":\"Could not find the function\"}");
		}
		c.webBanner = Publisher::bannerHash(jpeg);
		s.setSettings(c);
		CHECK(waitFor([&]() { return !pub.bannerMessage().isEmpty(); }));
		CHECK(pub.state() == Publisher::State::Published);
		const int n2 = count();
		s.addSong("Con banner rechazado", "Alguien");
		CHECK(waitFor([&]() { return count() == n2 + 1; }));
		CHECK(last().contains("p_songs"));
		waitFor([]() { return false; }, 150);
		CHECK_EQ(count(), n2 + 1); // no insiste con el banner rechazado
		c.webBanner.clear();
		s.setSettings(c);
		waitFor([]() { return false; }, 150);
	}

	// desactivar: deja de publicar y pide borrar la lista
	const int before = count();
	c.webEnabled = false;
	s.setSettings(c);
	pub.unpublish("otrocanal", c.webKey);
	CHECK(waitFor([&]() { return count() == before + 1; }));
	CHECK_EQ(last()["_path"].toString(), QString("/rest/v1/rpc/unpublish_catalog"));
	CHECK(waitFor([&]() { return pub.state() == Publisher::State::Off; }));
	s.addSong("No se publica", "Nadie");
	waitFor([]() { return false; }, 150);
	CHECK_EQ(count(), before + 1);
}

#ifndef _WIN32
// ---------------------------------------------------------------------------
// Servidor de chat simulado (se comporta como Twitch lo justo) para probar la
// conexion por hilos que usan Windows y macOS, sin salir de este equipo.
class FakeTwitch {
public:
	FakeTwitch()
	{
		m_listen = ::socket(AF_INET, SOCK_STREAM, 0);
		int yes = 1;
		::setsockopt(m_listen, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
		sockaddr_in addr{};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = 0;
		::bind(m_listen, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
		::listen(m_listen, 4);
		socklen_t len = sizeof(addr);
		::getsockname(m_listen, reinterpret_cast<sockaddr *>(&addr), &len);
		m_port = ntohs(addr.sin_port);
		m_thread = std::thread([this]() { run(); });
	}
	~FakeTwitch()
	{
		m_stop = true;
		m_thread.join();
		::close(m_listen);
	}
	int port() const { return m_port; }
	void inject(const std::string &line)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_outgoing.push_back(line + "\r\n");
	}
	void kick() { m_kick = true; }
	int connections() const { return m_connections; }
	QStringList received()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_received;
	}
	bool got(const QString &line) { return received().contains(line); }
	bool gotPrefix(const QString &prefix)
	{
		for (const QString &l : received())
			if (l.startsWith(prefix))
				return true;
		return false;
	}

private:
	void run()
	{
		while (!m_stop) {
			pollfd p{m_listen, POLLIN, 0};
			if (::poll(&p, 1, 20) <= 0)
				continue;
			const int fd = ::accept(m_listen, nullptr, nullptr);
			if (fd < 0)
				continue;
			m_connections++;
			m_kick = false;
			serve(fd);
			::close(fd);
		}
	}
	void serve(int fd)
	{
		std::string in, pass;
		while (!m_stop && !m_kick) {
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				for (const std::string &out : m_outgoing)
					(void)!::send(fd, out.data(), out.size(), MSG_NOSIGNAL);
				m_outgoing.clear();
			}
			pollfd p{fd, POLLIN, 0};
			if (::poll(&p, 1, 10) <= 0)
				continue;
			char buffer[2048];
			const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
			if (n <= 0)
				return;
			in.append(buffer, size_t(n));
			size_t nl;
			while ((nl = in.find('\n')) != std::string::npos) {
				std::string line = in.substr(0, nl);
				in.erase(0, nl + 1);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					m_received << QString::fromStdString(line);
				}
				if (line.rfind("PASS ", 0) == 0)
					pass = line;
				if (line.rfind("NICK ", 0) == 0) {
					const bool ok = pass.empty() || pass == "PASS oauth:tokenbueno1234567890";
					const std::string reply = ok ? ":tmi.twitch.tv 001 " + line.substr(5) + " :Welcome, GLHF!\r\n"
								     : ":tmi.twitch.tv NOTICE * :Login authentication failed\r\n";
					(void)!::send(fd, reply.data(), reply.size(), MSG_NOSIGNAL);
				}
			}
		}
	}

	int m_listen = -1, m_port = 0;
	std::atomic<bool> m_stop{false}, m_kick{false};
	std::atomic<int> m_connections{0};
	std::mutex m_mutex;
	std::vector<std::string> m_outgoing;
	QStringList m_received;
	std::thread m_thread;
};

static void testNativeLink()
{
	FakeTwitch server;
	const int port = server.port();
	int opened = 0, closed = 0;
	QStringList lines;
	{
		NativeLink link([port]() { return NativeConn::createLocalTest(port); });
		QObject::connect(&link, &ChatLink::opened, [&]() { opened++; });
		QObject::connect(&link, &ChatLink::closed, [&]() { closed++; });
		QObject::connect(&link, &ChatLink::lineReceived, [&](const QString &l) { lines << l; });
		CHECK(link.secure());
		link.start();
		link.sendLine("NICK antes_de_abrir"); // aun no ha conectado: se encola y sale al conectar
		CHECK(waitFor([&]() { return opened == 1; }));
		CHECK(waitFor([&]() { return server.got("NICK antes_de_abrir"); }));
		CHECK(waitFor([&]() { return lines.size() == 1; }));
		CHECK(lines.value(0).contains(" 001 "));

		// escribir mientras el otro hilo esta bloqueado leyendo
		for (int i = 0; i < 50; i++)
			link.sendLine(QStringLiteral("PRIVMSG #c :mensaje %1").arg(i));
		server.inject("PING :tmi.twitch.tv");
		server.inject(":a!a@a PRIVMSG #c :hola \xc3\xb1" "and\xc3\xba"); // UTF-8 partido para no confundir al compilador
		CHECK(waitFor([&]() { return server.got("PRIVMSG #c :mensaje 49"); }));
		CHECK(waitFor([&]() { return lines.size() == 3; }));
		CHECK_EQ(lines.value(1), QString("PING :tmi.twitch.tv"));
		CHECK_EQ(lines.value(2), QStringLiteral(":a!a@a PRIVMSG #c :hola \u00f1and\u00fa"));
		const QStringList got = server.received();
		CHECK_EQ(got.indexOf("PRIVMSG #c :mensaje 1") - got.indexOf("PRIVMSG #c :mensaje 0"), 1); // en orden

		// parar con el lector bloqueado: inmediato y sin senal de cierre
		QElapsedTimer t;
		t.start();
		link.stop();
		CHECK(t.elapsed() < 1000);
		waitFor([]() { return false; }, 100);
		CHECK_EQ(closed, 0);

		// el mismo objeto se puede volver a arrancar; si el servidor corta, avisa
		link.start();
		CHECK(waitFor([&]() { return opened == 2; }));
		server.kick();
		CHECK(waitFor([&]() { return closed == 1; }));
	}
	// destruir un enlace que nunca conecto (puerto sin servidor) no cuelga ni revienta
	{
		int failed = 0;
		NativeLink dead([]() { return NativeConn::createLocalTest(1); });
		QObject::connect(&dead, &ChatLink::closed, [&]() { failed++; });
		dead.start();
		CHECK(waitFor([&]() { return failed == 1; }));
	}
	{
		NativeLink none([]() { return std::unique_ptr<NativeConn>(); });
		int failed = 0;
		QObject::connect(&none, &ChatLink::closed, [&]() { failed++; });
		none.start();
		CHECK(waitFor([&]() { return failed == 1; }));
	}
}

static void testChatOverNativeLink()
{
	FakeTwitch server;
	qputenv("ACSL_NATIVE_TEST_PORT", QByteArray::number(server.port()));

	TwitchChat chat;
	QList<QPair<ChatUser, QString>> messages;
	QObject::connect(&chat, &TwitchChat::message,
			 [&](const ChatUser &u, const QString &text) { messages.append({u, text}); });

	// lectura anonima, que es como lo usa el plugin
	chat.configure("https://twitch.tv/MiCanal", "", "");
	CHECK(waitFor([&]() { return chat.state() == TwitchChat::State::Connected; }));
	CHECK(waitFor([&]() { return server.got("JOIN #micanal"); }));
	CHECK(server.gotPrefix("NICK justinfan"));
	CHECK(!server.gotPrefix("PASS "));
	CHECK(!chat.canSend());
	CHECK_EQ(chat.transport(), QString("prueba"));
	server.inject("@badges=moderator/1;display-name=Moder;mod=1 :moder!m@m.tmi.twitch.tv PRIVMSG #micanal :!sr 12");
	CHECK(waitFor([&]() { return messages.size() == 1; }));
	CHECK_EQ(messages.value(0).second, QString("!sr 12"));
	CHECK(messages.value(0).first.moderator);
	server.inject("PING :tmi.twitch.tv");
	CHECK(waitFor([&]() { return server.got("PONG :tmi.twitch.tv"); }));

	// si el servidor corta, reconecta solo
	const int before = server.connections();
	server.kick();
	CHECK(waitFor([&]() { return chat.state() == TwitchChat::State::Retrying; }));
	CHECK(waitFor([&]() { return server.connections() > before && chat.state() == TwitchChat::State::Connected; }, 6000));

	// con cuenta: se identifica y puede escribir
	chat.configure("micanal", "mibot", "oauth:tokenbueno1234567890");
	CHECK(waitFor([&]() { return chat.canSend(); }));
	CHECK(server.got("PASS oauth:tokenbueno1234567890"));
	CHECK(server.got("NICK mibot"));
	chat.send("hola\r\nJOIN #otro");
	CHECK(waitFor([&]() { return server.got("PRIVMSG #micanal :hola JOIN #otro"); }, 4000));
	CHECK(!server.got("JOIN #otro")); // sin inyeccion de comandos

	// token malo: sigue leyendo de forma anonima
	chat.configure("micanal", "mibot", "tokenmalo9876543210");
	CHECK(waitFor([&]() { return chat.authFailed() && chat.state() == TwitchChat::State::Connected; }, 6000));
	CHECK(!chat.canSend());

	chat.stop();
	CHECK(chat.state() == TwitchChat::State::Off);
	qunsetenv("ACSL_NATIVE_TEST_PORT");
}
#endif // !_WIN32

int main(int argc, char **argv)
{
	QCoreApplication app(argc, argv);
	// Utilidad: acsl-tests --import canciones.csv songlist.json
	if (argc == 4 && QString::fromLocal8Bit(argv[1]) == "--import") {
		QFile in(QString::fromLocal8Bit(argv[2]));
		if (!in.open(QIODevice::ReadOnly))
			return 2;
		Store s;
		const int added = s.importSongs(parseSongsCsv(QString::fromUtf8(in.readAll())));
		std::printf("%d canciones importadas\n", added);
		return s.save(QString::fromLocal8Bit(argv[3])) ? 0 : 3;
	}
	testMatcher();
	testRequests();
	testQueueFlow();
	testPersistence();
	testNumbering();
	testBarSections();
	testCsv();
	testBot();
	testIrc();
	testPublisher();
	testUpdater();
	testChangelog();
#ifndef _WIN32
	testNativeLink();
	testChatOverNativeLink();
#endif
	std::printf("%d comprobaciones, %d fallos\n", g_run, g_failed);
	return g_failed ? 1 : 0;
}

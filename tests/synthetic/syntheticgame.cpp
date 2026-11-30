// SPDX-License-Identifier: GPL-3.0-or-later
#include "syntheticgame.h"

#include <QMap>

#include <map>
#include <mutex>

namespace tavern::test {

namespace {

// SplitMix64 (Steele, Lea and Flood, "Fast splittable pseudorandom number
// generators", 2014): small, and the same sequence everywhere.
class Random {
public:
    explicit Random(quint64 seed) : m_state(seed) {}

    quint64 next()
    {
        quint64 z = (m_state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    // In [low, high].
    qint64 between(qint64 low, qint64 high) { return low + qint64(next() % quint64(high - low + 1)); }

    QByteArray hex8() { return QByteArray::number(next() & 0xffffffffu, 16).rightJustified(8, '0'); }

private:
    quint64 m_state;
};

quint64 seedOf(quint64 seed, const QByteArray &path)
{
    quint64 h = seed * 0x100000001b3ull + 0xcbf29ce484222325ull;
    for (const char c : path)
        h = (h ^ quint8(c)) * 0x100000001b3ull;
    return h;
}

// Bytes that look like a binary file: a header naming it, then 64-byte
// blocks that are either random or a repeat of an earlier block, so zlib
// has something to find but not everything.
QByteArray binaryContent(quint64 seed, const QByteArray &path, qsizetype size)
{
    Random random(seedOf(seed, path));
    QByteArray out = "synthetic " + path + "\n";
    while (out.size() < size) {
        if (out.size() > 256 && random.next() % 2 == 0) {
            const qsizetype from = qsizetype(random.next() % quint64(out.size() - 64));
            out += out.mid(from, 64);
        } else {
            for (int i = 0; i < 8; ++i) {
                const quint64 v = random.next();
                out.append(reinterpret_cast<const char *>(&v), 8);
            }
        }
    }
    out.truncate(size);
    return out;
}

// Lines of a strings table, "KEY\ttext".
QByteArray textContent(quint64 seed, const QByteArray &path, qsizetype size)
{
    static const char *const words[] = {"tavern", "card",  "deck",   "hero",  "spell", "minion", "board", "turn",
                                        "mana",   "quest", "battle", "arena", "inn",   "keeper", "draw",  "play"};
    Random random(seedOf(seed, path));
    QByteArray out;
    for (int line = 0; out.size() < size; ++line) {
        out += "KEY_" + QByteArray::number(line) + "\t";
        const int count = int(random.between(2, 7));
        for (int i = 0; i < count; ++i)
            out += QByteArray(words[random.next() % 16]) + (i + 1 < count ? " " : "\n");
    }
    out.truncate(size);
    return out;
}

const QList<QByteArray> allRegions{"CN", "EU", "KR", "TW", "US"};
const QList<QByteArray> allLocales{"deDE", "enUS", "frFR", "koKR", "plPL"};

class GameWriter {
public:
    GameWriter(SyntheticGame &game, quint64 seed) : m_game(game), m_seed(seed) {}

    // Adds a file; `target` and `rule` only for files the standard
    // selection picks.
    SyntheticFile &add(const QByteArray &path, const QByteArray &content, const QList<QByteArray> &tags, const QByteArray &espec,
                       const QString &target = {}, const QByteArray &rule = {})
    {
        SyntheticFile file{path, content, tags, false, espec};
        m_game.files.append(file);
        if (!rule.isEmpty()) {
            m_game.targets.insert(path, target);
            m_game.rules.insert(path, rule);
        }
        return m_game.files.last();
    }

    QByteArray binary(const QByteArray &path, qsizetype size) const { return binaryContent(m_seed, path, size); }
    QByteArray text(const QByteArray &path, qsizetype size) const { return textContent(m_seed, path, size); }

private:
    SyntheticGame &m_game;
    quint64 m_seed;
};

QList<QByteArray> tagsOf(std::initializer_list<QList<QByteArray>> groups)
{
    QList<QByteArray> tags;
    for (const QList<QByteArray> &group : groups)
        tags += group;
    return tags;
}

// An ESpec for a bundle of `size` bytes, as the recorded build encodes
// its bundles: one stored chunk when small, 64 KiB chunks when large.
QByteArray bundleEspec(qsizetype size)
{
    return size > 64 * 1024 ? QByteArray("b:64K*=n") : QByteArray("b:{*=n}");
}

} // namespace

bool hasTags(const SyntheticFile &file, const QList<QByteArray> &tags)
{
    for (const QByteArray &tag : tags)
        if (!file.tags.contains(tag))
            return false;
    return true;
}

SyntheticLayout standardLayout()
{
    SyntheticLayout layout;
    layout.tags = {
        {"Android", 1}, {"OSX", 1},         {"Windows", 1}, {"iOS", 1},  {"CN", 2},        {"EU", 2},      {"KR", 2},
        {"TW", 2},      {"US", 2},          {"deDE", 3},    {"enUS", 3}, {"frFR", 3},      {"koKR", 3},    {"plPL", 3},
        {"astc", 4},    {"dxt", 4},         {"initial", 5}, {"playsound", 5}, {"strings", 5}, {"base", 6}, {"bgs", 6},
        {"Development", 8}, {"Production", 8},
    };
    layout.withFileIndex = true;
    layout.archiveMembers = 200;
    layout.unusedArchiveMembers = 40;
    layout.varyFiller = true;
    layout.versionsRegions = {"us", "eu", "kr", "cn", "android_google"};
    layout.otherBuildRegion = "ios_cn";
    layout.cdnsRegions = {"us", "eu", "kr", "tw", "cn"};
    layout.cdnHosts = {"cdn-a.invalid", "cdn-b.invalid"};
    layout.fullConfigs = true;
    layout.versionsSeqn = 4000123;
    layout.cdnsSeqn = 3000456;
    return layout;
}

SyntheticGame standardGame(quint64 seed)
{
    SyntheticGame game;
    game.versionsName = QStringLiteral("0.1.0.1001.1");
    game.buildId = 1001;
    GameWriter w(game, seed);
    Random random(seed);
    const QList<QByteArray> osx{"OSX", "Production", "astc", "dxt"};
    const auto mac = [&](std::initializer_list<QList<QByteArray>> more) {
        QList<QByteArray> tags = osx + allRegions;
        for (const QList<QByteArray> &group : more)
            tags += group;
        return tags;
    };
    const QByteArray app = "Hearthstone.app/Contents/";
    const QByteArray data = app + "Resources/Data/";
    const QString dataTarget = QStringLiteral("Bin/Hearthstone_Data/");

    // Game data: the managed assemblies, Unity's files and a deeper path.
    for (const char *name : {"Assembly-CSharp", "Assembly-CSharp-firstpass", "mscorlib", "System", "System.Core", "UnityEngine",
                             "UnityEngine.CoreModule", "Mono.Security", "Synthetic.Bindings", "Synthetic.Commerce"}) {
        const QByteArray path = data + "Managed/" + name + ".dll";
        w.add(path, w.binary(path, random.between(3000, 40000)), mac({allLocales, {"initial", "base"}}), "b:{*=z}",
              dataTarget + QString::fromLatin1(path.mid(data.size())), "game-data");
    }
    for (const char *name : {"globalgamemanagers", "globalgamemanagers.assets", "level0", "resources.assets", "sharedassets0.assets",
                             "sharedassets1.assets", "Resources/unity default resources", "Resources/unity_builtin_extra",
                             "StreamingAssets/aa/OSX/catalog.json", "StreamingAssets/aa/OSX/settings.json"}) {
        const QByteArray path = data + name;
        w.add(path, w.binary(path, random.between(2000, 30000)), mac({allLocales, {"initial", "base"}}), "b:{4K=n,*=z}",
              dataTarget + QString::fromLatin1(path.mid(data.size())), "game-data");
    }
    {
        // One large member of an archive, stored and zlib chunks mixed.
        const QByteArray path = data + "sharedassets2.assets";
        w.add(path, w.binary(path, 200000), mac({allLocales, {"initial", "base"}}), "b:{16K=n,16K*=z}",
              dataTarget + QStringLiteral("sharedassets2.assets"), "game-data");
    }
    {
        // A file larger than 1 MiB whose first chunk is a whole MiB, stored
        // (the recorded build has stored chunks of more than a MiB).
        const QByteArray path = data + "sharedassets3.assets";
        w.add(path, w.binary(path, 1200000), mac({allLocales, {"initial", "base"}}), "b:{1M=n,*=z}",
              dataTarget + QStringLiteral("sharedassets3.assets"), "game-data");
    }
    // The player icon, moved next to the game data.
    w.add(app + "Resources/PlayerIcon.icns", icnsWith(w.binary("PlayerIcon.png", 6000)), mac({allLocales, {"initial"}}), "b:{*=z}",
          QStringLiteral("Bin/Hearthstone_Data/Resources/PlayerIcon.icns"), "player-icon");
    // The rest of the macOS app shell, left out; "data" in lower case is
    // not the game data.
    for (const char *name : {"Info.plist", "PkgInfo", "MacOS/Hearthstone", "Frameworks/libsynthetic.dylib",
                             "PlugIns/Synthetic.bundle/Contents/Info.plist", "Resources/PlayerIcon.icns.bak", "Resources/data/settings.txt"}) {
        const QByteArray path = app + name;
        // The program is one zlib chunk larger than 64 KiB.
        const qsizetype size = QByteArray(name).startsWith("MacOS/") ? 90000 : random.between(8, 3000);
        w.add(path, w.binary(path, size), mac({allLocales, {"initial"}}), size > 65536 ? "b:256K*=z" : "b:{*=z}", QString(), "drop-app-shell");
    }
    // The separate beta launcher, left out.
    for (const char *name : {"Info.plist", "PkgInfo", "MacOS/Hearthstone Beta Launcher", "Resources/AppIcon.icns"}) {
        const QByteArray path = "Hearthstone Beta Launcher.app/Contents/" + QByteArray(name);
        w.add(path, w.binary(path, random.between(8, 9000)), mac({allLocales, {"initial"}}), "b:{*=z}", QString(), "drop-beta-launcher");
    }

    // Bundles kept under their own path: most of the game.
    const char *const sets[] = {"initial_base_global", "initial_bgs_global", "base_global", "adventure_global", "bgs_global",
                                "cards_global", "heroes_global", "boards_global"};
    const char *const kinds[] = {"prefab", "texture", "material", "mesh", "anim", "shader"};
    for (int i = 0; i < 330; ++i) {
        const QByteArray set = sets[i % 8];
        const QByteArray path = "Data/OSX/" + set + "-" + random.hex8() + "-" + kinds[(i / 8) % 6] + "-" + QByteArray::number(i % 3)
                                + ".unity3d";
        // A few large bundles among many small ones.
        const qsizetype size = i % 47 == 5 ? random.between(70000, 150000) : random.between(600, 9000);
        const QByteArray content = set.contains("bgs") ? QByteArray("bgs") : QByteArray("base");
        w.add(path, w.binary(path, size), mac({allLocales, {set.startsWith("initial") ? "initial" : "base", content}}), bundleEspec(size),
              QString::fromLatin1(path), "same-path");
    }
    // Two paths with the same bytes: one object, two files.
    {
        const QByteArray content = w.binary("shared bundle", 4321);
        for (const char *path : {"Data/OSX/shared_global-0a0a0a0a-prefab-0.unity3d", "Data/OSX/shared_global-0b0b0b0b-prefab-0.unity3d"})
            w.add(path, content, mac({allLocales, {"base"}}), "b:{*=n}", QString::fromLatin1(path), "same-path");
    }
    // Paths the rules must leave alone.
    w.add("BlizzardBrowser/BlizzardBrowser.app/Contents/PkgInfo", "APPL????", mac({allLocales, {"initial"}}), "b:64K*=z",
          QStringLiteral("BlizzardBrowser/BlizzardBrowser.app/Contents/PkgInfo"), "same-path");
    w.add("BlizzardBrowser/BlizzardBrowser.app/Contents/Info.plist", w.text("browser plist", 1800), mac({allLocales, {"initial"}}),
          "b:{*=z}", QStringLiteral("BlizzardBrowser/BlizzardBrowser.app/Contents/Info.plist"), "same-path");
    w.add("hearthstone.app/Contents/Resources/Data/readme.txt", w.text("lower-case app", 700), mac({allLocales, {"initial"}}), "b:{*=z}",
          QStringLiteral("hearthstone.app/Contents/Resources/Data/readme.txt"), "same-path");

    // Per locale: strings and sound. Only enUS is selected.
    for (const QByteArray &locale : allLocales) {
        const bool selected = locale == "enUS";
        for (const char *name : {"GLOBAL", "GAMEPLAY", "TUTORIAL", "MISSION"}) {
            const QByteArray path = "Strings/" + locale + "/" + name + ".txt";
            w.add(path, w.text(path, random.between(1500, 12000)), tagsOf({osx, allRegions, {locale, "strings"}}), "b:{*=z}",
                  selected ? QString::fromLatin1(path) : QString(), selected ? QByteArray("same-path") : QByteArray());
        }
        for (int i = 0; i < (selected ? 14 : 3); ++i) {
            const QByteArray path = "Data/OSX/playsound_base_" + locale.toLower() + "-" + random.hex8() + "-audio-" + QByteArray::number(i)
                                    + ".unity3d";
            const qsizetype size = random.between(3000, 20000);
            SyntheticFile &file = w.add(path, w.binary(path, size), tagsOf({osx, allRegions, {locale, "playsound", "base"}}), "b:{*=n}",
                                        selected ? QString::fromLatin1(path) : QString(), selected ? QByteArray("same-path") : QByteArray());
            // Sound is fetched by its own key, as the recorded build's is.
            file.loose = i % 3 == 0;
        }
    }
    {
        // The largest file: a loose object of 64 KiB stored chunks.
        const QByteArray path = "Data/OSX/playsound_base_enus-" + random.hex8() + "-audio-99.unity3d";
        SyntheticFile &file = w.add(path, w.binary(path, 300000), mac({{"enUS", "playsound", "base"}}), "b:64K*=n",
                                    QString::fromLatin1(path), "same-path");
        file.loose = true;
    }
    // Selected although not every region carries it: the region is no
    // condition of the selection.
    for (int i = 0; i < 5; ++i) {
        const QByteArray path = "Data/OSX/regional_cn-" + random.hex8() + "-prefab-" + QByteArray::number(i) + ".unity3d";
        w.add(path, w.binary(path, random.between(800, 5000)), tagsOf({osx, {"CN"}, allLocales, {"base"}}), "b:{*=n}", QString::fromLatin1(path),
              "same-path");
    }

    // Not selected: other platforms and the development channel.
    for (int i = 0; i < 12; ++i) {
        const QByteArray path = i < 4 ? QByteArray(i == 0 ? "Hearthstone.exe" : i == 1 ? "UnityPlayer.dll" : i == 2 ? "Hearthstone_Data/globalgamemanagers"
                                                                                                               : "Hearthstone_Data/Managed/Assembly-CSharp.dll")
                                      : "Data/Win/base_global-" + random.hex8() + "-prefab-0.unity3d";
        w.add(path, w.binary(path, random.between(1000, 15000)), tagsOf({{"Windows", "Production", "astc", "dxt"}, allRegions, allLocales, {"base"}}),
              "b:{*=z}");
    }
    for (const char *platform : {"Android", "iOS"})
        for (int i = 0; i < 10; ++i) {
            const QByteArray path = "Data/" + QByteArray(platform) + "/base_global-" + random.hex8() + "-texture-0.unity3d";
            w.add(path, w.binary(path, random.between(1000, 12000)), tagsOf({{platform, "Production", "astc"}, allRegions, allLocales, {"base"}}),
                  "b:{*=n}");
        }
    w.add(data + "development.txt", w.text("development", 400), tagsOf({{"OSX", "Development", "astc", "dxt"}, allRegions, allLocales}),
          "b:{*=z}");
    // A handful of small loose objects among the bundles.
    for (int i = 0; i < 6; ++i)
        game.files[40 + i * 37].loose = true;
    return game;
}

SyntheticGame updatedGame(const SyntheticGame &base, quint64 seed)
{
    SyntheticGame game;
    game.versionsName = QStringLiteral("0.1.1.1002.1");
    game.buildId = 1002;
    GameWriter w(game, seed + 1);
    Random random(seed + 1);
    for (qsizetype i = 0; i < base.files.size(); ++i) {
        SyntheticFile file = base.files.at(i);
        // Removed: every 41st file.
        if (i % 41 == 13)
            continue;
        // Changed: every 23rd file gets new bytes of about the same size.
        if (i % 23 == 7)
            file.content = (file.path.endsWith(".txt") ? w.text(file.path, file.content.size() + 11)
                                                       : w.binary(file.path, file.content.size() + 11));
        game.files.append(file);
        if (base.rules.contains(file.path)) {
            game.targets.insert(file.path, base.targets.value(file.path));
            game.rules.insert(file.path, base.rules.value(file.path));
        }
    }
    const QList<QByteArray> osx{"OSX", "Production", "astc", "dxt"};
    for (int i = 0; i < 6; ++i) {
        const QByteArray path = "Data/OSX/patch_global-" + random.hex8() + "-prefab-" + QByteArray::number(i) + ".unity3d";
        SyntheticFile &file = w.add(path, w.binary(path, random.between(900, 7000)), tagsOf({osx, allRegions, allLocales, {"base"}}),
                                    "b:{*=n}", QString::fromLatin1(path), "same-path");
        file.loose = i == 0;
    }
    return game;
}

const StandardBuilds &standardBuilds(quint64 seed)
{
    static std::mutex lock;
    static std::map<quint64, StandardBuilds> made;
    const std::lock_guard guard(lock);
    const auto found = made.find(seed);
    if (found != made.end())
        return found->second;
    StandardBuilds builds;
    builds.game = standardGame(seed);
    builds.updateGame = updatedGame(builds.game, seed);
    const SyntheticLayout layout = standardLayout();
    builds.base = makeBuild(builds.game.files, builds.game.versionsName, builds.game.buildId, layout);
    builds.update = makeBuild(builds.updateGame.files, builds.updateGame.versionsName, builds.updateGame.buildId, layout, &builds.base);
    return made.emplace(seed, std::move(builds)).first->second;
}

} // namespace tavern::test

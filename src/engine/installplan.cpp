// SPDX-License-Identifier: GPL-3.0-or-later
#include "installplan.h"

#include <QHash>
#include <QSet>

#include <algorithm>

#include "blte.h"
#include "bpsv.h"
#include "encodingtable.h"
#include "installmanifest.h"

namespace tavern {

namespace {

// Declares `target` from `expression`, or returns its error from the
// enclosing function with `context` in front; keeps the step-by-step plan
// below readable.
#define TAVERN_TRY(target, expression, context)                                                                  \
    auto target = (expression);                                                                                  \
    if (!target)                                                                                                 \
        return target.error().within(context)

} // namespace

quint64 InstallPlan::installBytes() const
{
    quint64 total = 0;
    for (const PlannedFile &file : files)
        total += file.size;
    return total;
}

quint64 InstallPlan::droppedBytes() const
{
    quint64 total = 0;
    for (const DroppedEntry &entry : dropped)
        total += entry.size;
    return total;
}

qsizetype InstallPlan::downloadObjects() const
{
    QSet<QString> keys;
    for (const PlannedFile &file : files)
        keys.insert(toHex(file.encodingKey));
    return keys.size();
}

quint64 InstallPlan::downloadBytes() const
{
    QSet<QString> seen;
    quint64 total = 0;
    for (const PlannedFile &file : files) {
        const QString key = toHex(file.encodingKey);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        total += file.encodedSize.value_or(0);
    }
    return total;
}

Result<InstallPlan> planInstall(TactSource &source, const PlanRequest &request)
{
    // 1. Which build the region runs, and where its files are.
    TAVERN_TRY(versionsBody, source.patchTable(u"versions"), QStringLiteral("versions"));
    TAVERN_TRY(versions, parseBpsv(*versionsBody), QStringLiteral("versions"));
    TAVERN_TRY(version, findVersion(*versions, request.region), QStringLiteral("versions"));
    TAVERN_TRY(cdnsBody, source.patchTable(u"cdns"), QStringLiteral("cdns"));
    TAVERN_TRY(cdns, parseBpsv(*cdnsBody), QStringLiteral("cdns"));
    TAVERN_TRY(cdn, findCdn(*cdns, request.region), QStringLiteral("cdns"));
    return planBuild(source, request, *version, *cdn);
}

Result<InstallPlan> planBuild(TactSource &source, const PlanRequest &request, const VersionRecord &knownVersion,
                              const CdnRecord &cdn)
{
    InstallPlan plan;
    plan.product = QString::fromLatin1(hearthstoneProduct);
    plan.request = request;
    plan.tags = installTags(request.locale);
    plan.version = knownVersion;
    plan.cdn = cdn;
    const VersionRecord *version = &plan.version;

    // 2. The two configs, each checked against its name.
    TAVERN_TRY(buildBody, source.object(TactObject::BuildConfig, version->buildConfig), QStringLiteral("build config"));
    TAVERN_TRY(build, readBuildConfig(*buildBody, version->buildConfig), QStringLiteral("plan"));
    plan.buildConfig = *build;
    TAVERN_TRY(cdnBody, source.object(TactObject::CdnConfig, version->cdnConfig), QStringLiteral("CDN config"));
    TAVERN_TRY(cdnConfig, readCdnConfig(*cdnBody, version->cdnConfig), QStringLiteral("plan"));
    plan.cdnConfig = *cdnConfig;

    // 3. The encoding table, fetched by the EKey the build config gives.
    TAVERN_TRY(encodingObject, source.object(TactObject::EncodingTable, build->encoding.encodingKey),
               QStringLiteral("encoding table"));
    TAVERN_TRY(encodingDecoded,
               decodeBlte(*encodingObject, BlteExpected{build->encoding.encodingKey, build->encoding.contentKey,
                                                        build->encodingEncodedSize, build->encodingDecodedSize}),
               QStringLiteral("encoding table"));
    TAVERN_TRY(encoding, parseEncodingTable(encodingDecoded->content), QStringLiteral("plan"));

    // 4. The install manifest. The older build config variant gives only
    // its content key; the encoding table then names the object.
    Md5 installKey{};
    if (build->installEncodingKey) {
        installKey = *build->installEncodingKey;
    } else {
        const auto found = encoding->findContent(build->installContentKey);
        if (!found)
            return makeError(ErrorKind::NotFound, QStringLiteral("plan: the install manifest %1 is not in the encoding table")
                                                      .arg(toHex(build->installContentKey)));
        installKey = found->encodingKeys.front();
    }
    TAVERN_TRY(installObject, source.object(TactObject::InstallManifest, installKey), QStringLiteral("install manifest"));
    TAVERN_TRY(installDecoded,
               decodeBlte(*installObject, BlteExpected{installKey, build->installContentKey, build->installEncodedSize,
                                                       build->installDecodedSize}),
               QStringLiteral("install manifest"));
    TAVERN_TRY(manifest, parseInstallManifest(installDecoded->content), QStringLiteral("plan"));
    plan.manifestEntries = manifest->entries().size();

    // 5. The entries this install needs, and where each one goes.
    TAVERN_TRY(selected, manifest->select(plan.tags), QStringLiteral("plan"));
    plan.selectedEntries = selected->size();
    QHash<QString, QString> sourceOfTarget;
    for (const qsizetype i : *selected) {
        const InstallEntry &entry = manifest->entries().at(i);
        const auto content = encoding->findContent(entry.contentKey);
        if (!content)
            return makeError(ErrorKind::NotFound, QStringLiteral("plan: '%1' has content key %2, which the encoding table does not list")
                                                      .arg(entry.path, toHex(entry.contentKey)));
        if (content->contentSize != entry.size)
            return makeError(ErrorKind::Mismatch, QStringLiteral("plan: '%1' is %2 bytes in the install manifest and %3 in the encoding table")
                                                      .arg(entry.path)
                                                      .arg(entry.size)
                                                      .arg(content->contentSize));
        TAVERN_TRY(target, installTarget(entry.path), QStringLiteral("plan"));
        if (target->dropped()) {
            plan.dropped.append(DroppedEntry{entry.path, target->rule, entry.size, entry.contentKey});
            continue;
        }
        const auto clash = sourceOfTarget.constFind(target->path);
        if (clash != sourceOfTarget.cend())
            return makeError(ErrorKind::Ambiguous, QStringLiteral("plan: '%1' and '%2' both go to '%3'")
                                                       .arg(*clash, entry.path, target->path));
        sourceOfTarget.insert(target->path, entry.path);
        const Md5 encodingKey = content->encodingKeys.front();
        const auto object = encoding->findEncoded(encodingKey);
        plan.files.append(PlannedFile{target->path, entry.path, target->rule, entry.size, entry.contentKey, encodingKey,
                                      object ? std::optional<quint64>(object->encodedSize) : std::nullopt});
    }
    std::sort(plan.files.begin(), plan.files.end(), [](const PlannedFile &a, const PlannedFile &b) { return a.path < b.path; });
    return plan;
}

#undef TAVERN_TRY

} // namespace tavern

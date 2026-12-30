#include "core/miko_job.hpp"
#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QRegularExpression>
#include <QThread>
#include <QUuid>

namespace mma::core {
namespace {
bool validToken(const QString& token) {
    static const QRegularExpression re(QStringLiteral("\\A[a-zA-Z0-9_-]{32,128}\\z"));
    return re.match(token).hasMatch();
}
}  // namespace

MikoJob requestMikoOpening(const MikoServer& server, const MikoCopy& copy, const QString& lang,
                           const std::function<void()>& check) {
    MikoJob job{mikoUiUrl(server), {}, {}, lang};
    if (!server.health.value(u"open_job_v1").toBool()) return job;
    if (!toStringList(server.health.value(u"supported_target_langs")).contains(lang) ||
        copy.revision.isEmpty() || copy.uid.isEmpty() || !winPathsEqual(realDir(copy.folder), copy.folder))
        throw diag::AppError("Проверьте язык и рабочую папку Miko.");
    job.nonce = QUuid::createUuid().toString(QUuid::Id128);
    const JsonObject payload{{"folder_path", copy.folder}, {"target_lang", lang},
                             {"revision", copy.revision}, {"request_id", job.nonce}};
    const auto response = mikoRequest(server, "/open_job", payload, check).asObject();
    job.token = response.value(u"token").toString();
    if (response.value(u"status").toString() != "created" || !response.value(u"single_use").toBool() ||
        response.value(u"request_id").toString() != job.nonce || !validToken(job.token))
        throw diag::AppError("Студия не подтвердила одноразовый доступ к главе.");
    // Only an opaque token is visible to the browser, never a local path.
    job.url += "#job=" + job.token;
    return job;
}

bool confirmMikoOpening(const MikoServer& server, const MikoJob& job, const MikoCopy& copy,
                        const std::function<void()>& check) {
    if (!validToken(job.token) || job.nonce.isEmpty() || !server.health.value(u"open_job_v1").toBool()) return false;
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (check) check();
        const auto state = mikoRequest(server, "/open_job/" + job.token, std::nullopt, check).asObject();
        if (state.value(u"request_id").toString() != job.nonce) return false;
        const auto status = state.value(u"status").toString();
        if (status != "pending") {
            return status == "opened" && state.value(u"target_lang").toString() == job.lang &&
                   state.value(u"revision").toString() == copy.revision &&
                   winPathsEqual(state.value(u"source_dir").toString(), copy.folder);
        }
        QThread::msleep(300);
    }
    return false;
}
}  // namespace mma::core

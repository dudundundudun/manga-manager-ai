#include "core/miko_private.hpp"
#include "core/diagnostics.hpp"
#include <QRegularExpression>

namespace mma::core {

MikoLock requireMikoLock(const MikoServer& server, const QString& model) {
    const auto& health = server.health;
    const auto guarantee = health.value(u"local_only_v1").asObject();
    const MikoLock lock{guarantee.value(u"lock_id").toString(), guarantee.value(u"model").toString(),
                        health.value(u"translation_profile").toString()};
    static const QRegularExpression id(QStringLiteral("\\A[A-Za-z0-9_-]{1,128}\\z"));
    if (health.value(u"runtime").toString() != "rust" || health.value(u"status").toString() != "ready" ||
        !health.value(u"engines_ready").toBool() || !id.match(lock.id).hasMatch() || lock.model.trimmed().isEmpty() ||
        lock.profile.trimmed().isEmpty() || (!model.isEmpty() && model != lock.model) ||
        guarantee.value(u"scope").toString() != "run" || !guarantee.value(u"locked").toBool() ||
        !guarantee.value(u"model_ready").toBool() || !guarantee.value(u"includes_retries").toBool() ||
        guarantee.value(u"outbound").toBool(true) || guarantee.value(u"cloud_fallback").toBool(true)) {
        throw diag::AppError("Miko не подтвердила локальную модель и запрет сети на всё задание. Приватный перевод недоступен.");
    }
    return lock;
}

JsonValue privateMikoRequest(const MikoServer& server, const MikoLock& lock, const QString& endpoint,
                             const std::optional<JsonObject>& payload, const std::function<void()>& check) {
    // A dedicated endpoint is essential. Older Miko versions silently discard
    // enforce_local_only when deserializing a normal translate_folder request.
    if (endpoint != "/translate_folder_local" || !payload || requireMikoLock(server, lock.model) != lock ||
        payload->value(u"model").toString() != lock.model)
        throw diag::AppError("Изменились условия локального перевода. Задание не отправлено.");
    auto body = *payload;
    body.insert("lock_id", lock.id);
    const auto response = mikoRequest(server, endpoint, body, check).asObject();
    if (response.value(u"status").toString() == "busy") return response;
    if (response.value(u"status").toString() != "started" || response.value(u"run_id").toString().isEmpty() ||
        !response.value(u"local_only_locked").toBool() || response.value(u"lock_id").toString() != lock.id ||
        response.value(u"model").toString() != lock.model) {
        throw diag::AppError("Студия не подтвердила условия приватного запуска. Проверьте очередь Miko. Повтора не будет.");
    }
    return response;
}
}  // namespace mma::core

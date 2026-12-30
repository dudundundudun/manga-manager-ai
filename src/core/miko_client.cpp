#include "core/miko_client.hpp"
#include "core/miko_private.hpp"

#include "core/diagnostics.hpp"
#include "core/win_paths.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace mma::core {
namespace {

class ProbeError : public diag::AppError {
public:
    explicit ProbeError(bool unavailable)
        : AppError(unavailable ? "Miko не отвечает. Запустите студию или укажите её папку."
                               : "На этом порту не удалось подтвердить готовность Miko."),
          retry(unavailable) {}
    bool retry;
};

bool isStudio(const JsonObject& health) {
    static const QRegularExpression version(QStringLiteral("^[1-9][0-9]{0,3}\\.[0-9]{1,4}\\.[0-9]{1,4}\\z"));
    const auto languages = toStringList(health.value(u"supported_target_langs"));
    // An editor with no OCR models installed is still safe to open manually.
    return health.value(u"runtime").toString() == "rust"
        && health.value(u"status").toString() == "ready"
        && version.match(health.value(u"version").toString()).hasMatch()
        && health.value(u"engines_ready").isBool()
        && !health.value(u"folder_job").asObject().value(u"status").toString().isEmpty()
        && !health.value(u"translation_profile").toString().trimmed().isEmpty()
        && languages.contains("ru") && languages.contains("en") && languages.contains("romaji")
        && health.value(u"ocr_capabilities").isObject();
}

bool launchStudio(const ProcessLaunchSpec& spec) {
    QProcess process;
    process.setProgram(spec.program);
    process.setArguments(spec.args);
    process.setWorkingDirectory(spec.workingDir);
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    return process.startDetached();
}

}  // namespace

MikoServer probeMiko(quint16 port, const std::function<void()>& check) {
    if (!port) throw diag::AppError("Укажите порт Miko.");
    LoopbackHttpRequest request;
    request.port = port;
    request.path = QStringLiteral("/health");
    request.timeoutMs = 3000;
    request.maxBodyBytes = 4 << 20;
    const auto response = loopbackHttpRawRequest(request, check);
    if (!response.transportError.isEmpty() || response.statusCode == 0 || response.statusCode == 503)
        throw ProbeError(true);
    if (response.statusCode != 200 || response.truncated || response.body.size() > request.maxBodyBytes)
        throw ProbeError(false);
    auto parsed = parseJson(response.body);
    if (!parsed || !isStudio(parsed->asObject())) throw ProbeError(false);
    return {port, std::move(*parsed).asObject()};
}

MikoServer connectMiko(quint16 port, const QString& studioDir, const std::function<void()>& check,
                       const MikoLaunch& launch, const std::function<quint16()>& freePort) {
    try {
        return probeMiko(port, check);
    } catch (const ProbeError&) {
        if (studioDir.trimmed().isEmpty()) throw;
    }

    if (check) check();
    if (QDir::fromNativeSeparators(studioDir).startsWith("//") || studioDir.contains(QChar::Null))
        throw diag::AppError("Выберите локальную папку программы Miko.");
    ProcessLaunchSpec spec;
    spec.workingDir = realDir(studioDir);
    spec.program = winJoinPath(spec.workingDir, "miko-studio-rs.exe");
    const auto file = tryLstatWin(spec.program);
    if (!file || file->isLink() || !file->isRegularFile())
        throw diag::AppError("В выбранной папке нет программы miko-studio-rs.exe.");
    const quint16 selected = freePort ? freePort() : pickFreeLoopbackPort();
    if (!selected) throw diag::AppError("Не удалось выбрать свободный порт Miko.");
    spec.args = {"--base-dir", spec.workingDir, "--host", "127.0.0.1", "--port",
                 QString::number(selected), "--no-browser", "--no-auto-setup"};
    if (!(launch ? launch(spec) : launchStudio(spec))) throw diag::AppError("Не удалось запустить Miko.");

    QElapsedTimer timer;
    timer.start();
    do {
        try {
            return probeMiko(selected, check);
        } catch (const ProbeError& error) {
            if (!error.retry) throw;
        }
        QThread::msleep(200);
    } while (timer.elapsed() < 20000);
    throw diag::AppError("Студия ещё не ответила. Дождитесь запуска Miko и повторите попытку.");
}

QString mikoUiUrl(const MikoServer& server) {
    if (!server.port || !isStudio(server.health)) throw ProbeError(false);
    return QStringLiteral("http://127.0.0.1:%1/ui").arg(server.port);
}

JsonValue mikoRequest(const MikoServer& server, const QString& endpoint,
                      const std::optional<JsonObject>& payload, const std::function<void()>& check) {
    static const QRegularExpression safeEndpoint(QStringLiteral("^/?[a-zA-Z0-9_-]+(?:/[a-zA-Z0-9_-]+)*\\z"));
    if (!safeEndpoint.match(endpoint).hasMatch()) throw diag::AppError("Недопустимый адрес команды Miko.");
    if (!isStudio(server.health)) throw ProbeError(false);
    const auto current = probeMiko(server.port, check);
    if (current.health.value(u"version") != server.health.value(u"version"))
        throw diag::AppError("Версия Miko изменилась. Откройте студию повторно.");
    if (endpoint.startsWith("/open_job") && !current.health.value(u"open_job_v1").toBool())
        throw diag::AppError("Этот экземпляр Miko не поддерживает одноразовое открытие.");
    if (endpoint == "/translate_folder_local" || endpoint == "translate_folder_local") {
        const auto lock = requireMikoLock(server);
        if (requireMikoLock(current) != lock || !payload || payload->value(u"lock_id").toString() != lock.id ||
            payload->value(u"model").toString() != lock.model)
            throw diag::AppError("Модель, профиль или гарантия локальной обработки изменились. Передача отменена.");
    }

    LoopbackHttpRequest request;
    request.port = server.port;
    request.path = endpoint.startsWith('/') ? endpoint : '/' + endpoint;
    request.maxBodyBytes = 32 << 20;
    if (payload) {
        request.method = QStringLiteral("POST");
        request.headers.insert("Content-Type", "application/json");
        request.body = dumpJsonUtf8(*payload);
    }
    const auto response = loopbackHttpRawRequest(request, check);
    if (!response.transportError.isEmpty() || !response.statusCode)
        throw diag::AppError("Нет ответа от Miko. Проверьте состояние задания в студии.");
    if (response.statusCode == 409) return JsonObject{{"status", "busy"}};
    if (response.statusCode == 403)
        throw diag::AppError("Miko не разрешила доступ. Откройте папку в студии через кнопку «Путь».");
    if (response.statusCode != 200)
        throw diag::AppError(QStringLiteral("Miko вернула HTTP %1.").arg(response.statusCode).toStdString());
    if (response.truncated || response.body.size() > request.maxBodyBytes)
        throw diag::AppError("Слишком большой ответ от Miko.");
    auto parsed = parseJson(response.body);
    if (!parsed || (!parsed->isObject() && !(parsed->isNull() && request.path == "/folder_recovery")))
        throw diag::AppError("Некорректный ответ от Miko.");
    return std::move(*parsed);
}

}  // namespace mma::core

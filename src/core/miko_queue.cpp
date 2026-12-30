#include "core/miko_queue.hpp"
#include "core/ai_cluster.hpp"
#include "core/diagnostics.hpp"
#include "core/miko_private.hpp"
#include "core/win_paths.hpp"

namespace mma::core {
namespace {
using Check = std::function<void()>;

QString runKey(const QString& uid, const QString& lang) {
    return "miko.run." + identifier({uid, lang});
}

void requireRun(bool ok, const char* why) {
    if (!ok) throw diag::AppError(why);
}

QueueRun decode(const JsonObject& saved) {
    return {saved.value(u"run_id").toString(), saved.value(u"status").toString(), saved.value(u"model").toString(),
            int(saved.value(u"done").toInt64()), int(saved.value(u"total").toInt64()),
            saved.value(u"local").toBool(), {}};
}

bool sameChapter(const JsonObject& state, const MikoCopy& copy, const QString& lang) {
    return winPathsEqual(state.value(u"source_dir").toString(), copy.folder) &&
           winPathsEqual(state.value(u"output_dir").toString(), copy.folder + "_" + lang.toUpper()) &&
           state.value(u"target_lang").toString() == lang;
}

bool active(const QString& status) {
    return status == "starting" || status == "running" || status == "stopping";
}

void stopRun(const MikoServer& server, QueueRun& run, const Check& check) {
    requireRun(!run.id.isEmpty(), "Студия ещё не подтвердила номер задания. Проверьте очередь в Miko.");
    const JsonObject payload{{"action", "stop"}, {"run_id", run.id}};
    const auto response = mikoRequest(server, "/folder_control", payload, check).asObject();
    const auto status = response.value(u"status").toString();
    requireRun(response.value(u"run_id").toString() == run.id && (status == "stopping" || status == "stopped"),
               "Студия не подтвердила остановку этого задания. Проверьте его состояние.");
    run.status = status;
}

bool offline(Store& store) {
    return store.getOr("config", {}).asObject().value(u"offline_only").toBool() ||
           !isExternalNetworkAllowed(store.getOr("ai_assistant", {}).asObject());
}

bool matchesRecovery(const JsonObject& saved, const QueueRun& run, const MikoCopy& copy, const QString& lang) {
    const auto request = saved.value(u"request").asObject();
    auto model = request.value(u"ollama_model").toString();
    if (model.isEmpty()) model = request.value(u"model").toString();
    return !run.id.isEmpty() && saved.value(u"run_id").toString() == run.id &&
           winPathsEqual(request.value(u"folder_path").toString(), copy.folder) &&
           request.value(u"target_lang").toString() == lang && model == run.model &&
           toStringList(request.value(u"selected_files")) == copy.filenames &&
           saved.value(u"total").toInt64(-1) == run.total;
}
}  // namespace

std::optional<QueueRun> savedMikoRun(Store& store, const QString& uid, const QString& lang) {
    const auto value = store.get(runKey(uid, lang));
    if (!value || !value->isObject()) return {};
    return decode(value->asObject());
}

QueueRun mikoQueue(Store& store, const Item& original, const MikoCopy& copy, const MikoServer& server,
                   const QString& lang, QueueAction action, const QString& model, bool local, const Check& check) {
    requireRun(!original.uid.isEmpty() && (lang == "ru" || lang == "en" || lang == "romaji"),
               "Не удалось определить издание или язык.");
    const auto key = runKey(original.uid, lang);
    auto saved = store.getOr(key, JsonObject{}).asObject();
    QueueRun run = decode(saved);
    auto save = [&] {
        saved.insert("run_id", run.id);
        saved.insert("status", run.status);
        saved.insert("model", run.model);
        saved.insert("done", run.done);
        saved.insert("total", run.total);
        saved.insert("local", run.local);
        store.set(key, saved);
    };
    if (action != QueueAction::Start) {
        requireRun(!saved.empty() && saved.value(u"port").toInt64() == server.port &&
                   saved.value(u"version") == server.health.value(u"version"),
                   "Выберите порт и версию Miko, где было запущено задание.");
        if (action == QueueAction::Stop) {
            stopRun(server, run, check);
            save();
            return run;
        }
        requireRun(saved.value(u"revision").toString() == copy.revision &&
                   winPathsEqual(saved.value(u"folder").toString(), copy.folder),
                   "Рабочая папка или версия главы изменилась. Откройте исходное задание.");
    }
    requireRun(original.uid == copy.uid, "Задание относится к другому изданию.");
    if (action == QueueAction::Start || action == QueueAction::Recover) {
        const bool recover = action == QueueAction::Recover;
        requireRun(!model.trimmed().isEmpty() && model.size() <= 256 && model.toLower() != "auto",
                   "Выберите конкретный обработчик перевода.");
        requireRun(local || !offline(store), "В режиме «Только офлайн» разрешён только приватный запуск.");
        requireRun(recover || saved.empty() || saved.value(u"checked").toBool(),
                   "Сначала проверьте состояние предыдущего задания и готовность страниц.");
        requireRun(!recover || (model == run.model && local == run.local && !run.id.isEmpty()),
                   "Восстановить можно только тот же запуск и обработчик.");
        requireRun(!recover || run.status == "recoverable" ||
                   (saved.value(u"checked").toBool() && (run.status == "partial" || run.status == "error" ||
                                                          run.status == "stopped")),
                   "Перед восстановлением обновите состояние задания и проверьте страницы.");
        const auto lock = local ? requireMikoLock(server, model) : MikoLock{};
        if (recover && local)
            requireRun(saved.value(u"lock_id").toString() == lock.id && saved.value(u"profile").toString() == lock.profile,
                       "Локальный профиль изменился. Восстановление остановлено.");
        verifyMikoCopy(original, copy, check);
        JsonObject payload{{"folder_path", copy.folder}, {"target_lang", lang}, {"model", model},
                           {"ollama_model", model}, {"skip_existing", true}, {"force_retranslate", false},
                           {"selected_files", toJsonArray(copy.filenames)}};
        if (recover) {
            const auto previous = mikoRequest(server, "/folder_recovery", std::nullopt, check).asObject();
            requireRun(matchesRecovery(previous, run, copy, lang), "У студии нет подходящей записи восстановления для этой главы.");
            payload.insert("recovery_id", run.id);
        }
        if (check) check();
        // Persist uncertainty before the only POST. A dropped response, a crash
        // or cancellation cannot cause an automatic second translation.
        if (!recover) run = {};
        run.model = model;
        run.local = local;
        run.total = int(copy.filenames.size());
        run.status = "unknown";
        saved = {{"revision", copy.revision}, {"folder", copy.folder}, {"lang", lang}, {"uid", original.uid},
                 {"port", int(server.port)}, {"version", server.health.value(u"version")}, {"checked", false},
                 {"profile", server.health.value(u"translation_profile")}, {"lock_id", lock.id}};
        save();
        const auto response = (local ? privateMikoRequest(server, lock, "/translate_folder_local", payload, check)
                                     : mikoRequest(server, "/translate_folder", payload, check)).asObject();
        if (response.value(u"status").toString() == "busy") {
            run.status = "waiting";
        } else {
            requireRun(response.value(u"status").toString() == "started" && sameChapter(response, copy, lang) &&
                       !response.value(u"run_id").toString().isEmpty(),
                       "Старт не подтверждён. Проверьте состояние в Miko перед повтором.");
            run.id = response.value(u"run_id").toString();
            run.status = "starting";
        }
        save();
        return run;
    }

    // Refresh is read-only on the server except for an emergency stop when
    // an active private session loses the conditions it guaranteed.
    const auto state = mikoRequest(server, "/folder_status", std::nullopt, check).asObject();
    const auto live = state.value(u"live").asObject();
    const auto remoteId = live.value(u"run_id").toString();
    const auto status = state.value(u"status").toString();
    const bool same = !remoteId.isEmpty() && sameChapter(state, copy, lang) &&
                      (remoteId == run.id || (run.id.isEmpty() && run.status == "unknown" &&
                                              state.value(u"active_model").toString() == run.model));
    if (same) {
        run.id = remoteId;
        if (run.local && active(status)) {
            try {
                const auto current = requireMikoLock(probeMiko(server.port, check), run.model);
                requireRun(current.id == saved.value(u"lock_id").toString() &&
                           current.profile == saved.value(u"profile").toString() &&
                           live.value(u"local_only_locked").toBool() &&
                           state.value(u"active_model").toString() == run.model,
                           "Изменились условия приватной обработки.");
            } catch (const diag::AppError&) {
                run.status = "error";
                save();
                stopRun(server, run, check);
                save();
                throw diag::AppError("Условия приватного режима изменились. Студии отправлена команда остановки.");
            }
        }
        const auto done = state.value(u"done").toInt64(-1);
        requireRun(done >= 0 && done <= run.total && state.value(u"total").toInt64(-1) == run.total,
                   "Студия сообщила некорректное число страниц.");
        run.done = int(done);
        run.status = status;
        if (active(status)) {
            save();
            return run;
        }
        requireRun(status == "completed" || status == "partial" || status == "stopped" || status == "error",
                   "Неизвестное состояние задания. Проверьте очередь в Miko.");
    } else if (active(status)) {
        run.status = "waiting";
        save();
        return run;
    } else {
        const auto previous = mikoRequest(server, "/folder_recovery", std::nullopt, check).asObject();
        if (matchesRecovery(previous, run, copy, lang)) {
            run.status = "recoverable";
            save();
            return run;
        }
        requireRun(status == "idle" || status == "completed" || status == "partial" || status == "stopped" || status == "error",
                   "Не удалось сверить состояние очереди.");
        run.status = "partial";
    }
    save();
    run.result = inspectMiko(store, original, copy, server, lang, check);
    run.done = run.result->ready;
    if (run.result->edition) run.status = "verified";
    else if (run.status == "completed") run.status = "partial";
    saved.insert("checked", true);
    save();
    return run;
}
}  // namespace mma::core

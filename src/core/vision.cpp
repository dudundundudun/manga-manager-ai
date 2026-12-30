#include "core/vision.hpp"
#include "core/models.hpp"
#include "core/win_paths.hpp"

#include <QBuffer>
#include <QFile>
#include <QRandomGenerator>

namespace mma::core {
VisionPair visionPair(const LocalModel& model) {
    if (model.key != "qwen35" && model.key != "gemma26")
        throw ModelError(QStringLiteral("Для зрения выберите Qwen 35B или Gemma 26B."));
    const auto identity = model.identity();
    const auto mtmd = lstatWin(winJoinPath(winParentPath(serverExe()), "mtmd.dll"));
    if (!mtmd.isRegularFile() || mtmd.isLink() || !mtmd.size)
        throw ModelError(QStringLiteral("Не найден модуль зрения mtmd.dll."));
    VisionPair pair{model, {}, {}};
    for (const auto& file : enumerateDirectory(realDir(winParentPath(model.firstFile())))) {
        const auto lower = file.name.toLower();
        if (!file.isRegularFile() || file.isLink() || !lower.startsWith("mmproj") || !lower.endsWith(".gguf")) continue;
        QFile in(file.fullPath);
        if (!in.open(QIODevice::ReadOnly)) continue;
        const auto head = in.read(65536);
        const auto hint = lower + QString::fromLatin1(head).toLower();
        if (!head.startsWith("GGUF") || hint.contains(model.key == "qwen35" ? "gemma" : "qwen")) continue;
        if (!pair.projector.isEmpty()) throw ModelError(QStringLiteral("Рядом с моделью несколько проекторов. Оставьте один подходящий mmproj."));
        pair.projector = file.fullPath;
        pair.fingerprint = identifier({identity, file.fullPath, file.size, file.mtimeNs, mtmd.size, mtmd.mtimeNs});
    }
    if (pair.projector.isEmpty()) throw ModelError(QStringLiteral("Не найден совместимый mmproj*.gguf рядом с моделью."));
    return pair;
}

VisionSession::VisionSession(const VisionPair& pair, const VisionCheck& check) {
    const auto current = visionPair(pair.model);
    if (current.fingerprint != pair.fingerprint || current.projector != pair.projector)
        throw ModelError(QStringLiteral("Модель или проектор изменились."));
    session_ = LocalAiSession::openUnsloth(pair.model.firstFile(), pickFreeLoopbackPort(), check, {}, pair.projector);
    QFile key(session_.keyFilePath());
    if (!key.open(QIODevice::ReadOnly)) throw ModelError(QStringLiteral("Не удалось открыть локальный сеанс."));
    secret_ = QString::fromLatin1(key.readAll().trimmed());
    if (secret_.isEmpty()) throw ModelError(QStringLiteral("Отсутствует ключ локального сеанса."));
    QImage probe(128, 128, QImage::Format_RGB32);
    const bool red = QRandomGenerator::global()->bounded(2) == 1;
    probe.fill(red ? Qt::red : Qt::blue);
    if (ask(probe, "What is the image color? Answer only RED or BLUE.", check).toUpper() != (red ? "RED" : "BLUE"))
        throw ModelError(QStringLiteral("Модель не распознала тестовое изображение. Проверьте проектор."));
}

QString VisionSession::ask(const QImage& image, const QString& prompt, const VisionCheck& check) const {
    if (check) check();
    QByteArray png;
    QBuffer out(&png);
    const auto scaled = image.width() > 2048 || image.height() > 2048
        ? image.scaled(2048, 2048, Qt::KeepAspectRatio, Qt::SmoothTransformation) : image;
    if (!out.open(QIODevice::WriteOnly) || !scaled.save(&out, "PNG"))
        throw ModelError(QStringLiteral("Невозможно подготовить изображение."));
    JsonArray content{
        JsonObject{{"type","image_url"}, {"image_url",JsonObject{{"url","data:image/png;base64," + QString::fromLatin1(png.toBase64())}}}},
        JsonObject{{"type","text"}, {"text",prompt}}};
    LoopbackHttpRequest req;
    req.port = session_.port();
    req.path = "/v1/chat/completions";
    req.method = "POST";
    req.headers = {{"Authorization", "Bearer " + secret_}, {"Content-Type","application/json"}};
    req.timeoutMs = 120000;
    req.body = dumpJsonUtf8(JsonObject{{"messages",JsonArray{JsonObject{{"role","user"},{"content",std::move(content)}}}},
                                      {"temperature",0},{"max_tokens",1536},{"stream",false}});
    const auto response = loopbackHttpRawRequest(req, check);
    if (check) check();
    if (response.statusCode == 200 && !response.truncated && response.transportError.isEmpty()) {
        const auto json = parseJson(response.body);
        const auto choices = json ? json->asObject().value(u"choices").asArray() : JsonArray{};
        if (!choices.empty()) {
            const auto text = choices.front().asObject().value(u"message").asObject().value(u"content").toString().trimmed();
            if (!text.isEmpty()) return text;
        }
    }
    throw ModelError(QStringLiteral("Локальная модель не вернула ответ на изображение."));
}
}  // namespace mma::core

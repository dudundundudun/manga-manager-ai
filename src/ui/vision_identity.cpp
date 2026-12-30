#include "ui/vision_identity.hpp"

#include "core/ai_cluster.hpp"
#include "core/vision.hpp"
#include "core/vision_identity.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"
#include "ui/task_runner.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QVBoxLayout>

namespace mma::ui {

void showCoverIdentity(MainWindow& window, const core::Item& item, QWidget* parent) {
    if (!window.hasOpenProfile() || item.offline || item.pages.empty()) return;
    const auto db = window.activeDbPath();
    const bool online = !window.config().offlineOnly &&
        core::isExternalNetworkAllowed(window.store()->getOr("ai_assistant", {}).asObject());
    QDialog dialog(parent);
    dialog.setWindowTitle("Обложка и выходные данные");
    dialog.resize(670, 590);
    auto* layout = new QVBoxLayout(&dialog);
    auto* top = new QHBoxLayout;
    for (const int index : {0, int(item.pages.size()) - 1}) {
        auto* page = new QLabel;
        page->setPixmap(loadCoverPixmap(item, 104, 136, index));
        page->setToolTip(index == 0 ? "Обложка" : "Последняя страница");
        top->addWidget(page);
        if (item.pages.size() == 1) break;
    }
    auto* current = makeLabel(QStringLiteral("В библиотеке\n%1\n%2\n%3")
        .arg(item.title, item.author, window.workMeta().value(item.uid).titleJp), "muted", true);
    current->setTextFormat(Qt::PlainText);
    top->addWidget(current, 1);
    layout->addLayout(top);
    auto* options = new QWidget;
    auto* form = new QFormLayout(options);
    form->setContentsMargins(0, 0, 0, 0);
    auto* profile = new QComboBox;
    for (const QString& key : {QStringLiteral("qwen35"), QStringLiteral("gemma26")})
        profile->addItem(core::findModelProfile(key)->name, key);
    profile->setPlaceholderText("Выберите модель на этом ПК");
    profile->setCurrentIndex(-1);
    form->addRow("Локальная модель", profile);
    auto* sites = new QHBoxLayout;
    auto* dl = new QCheckBox("DLsite");
    auto* eh = new QCheckBox("E-Hentai");
    dl->setEnabled(online);
    eh->setEnabled(online);
    sites->addWidget(dl);
    sites->addWidget(eh);
    form->addRow(online ? "Разрешить сверку в сети" : "Сверка отключена в офлайн-режиме", sites);
    layout->addWidget(options);
    auto* recognize = makeButton("Распознать на этом ПК", {}, "eye");
    recognize->setEnabled(false);
    layout->addWidget(recognize);
    auto* status = makeLabel("Проверьте предложенные данные перед сохранением.", "muted", true);
    status->setTextFormat(Qt::PlainText);
    layout->addWidget(status);
    auto* result = new QWidget;
    auto* fields = new QFormLayout(result);
    fields->setContentsMargins(0, 0, 0, 0);
    auto* title = new QLineEdit;
    auto* circle = new QLineEdit;
    auto* author = new QLineEdit;
    auto* sources = new QPlainTextEdit;
    sources->setReadOnly(true);
    sources->setMaximumHeight(90);
    auto* replace = new QCheckBox("Разрешить замену заполненного названия и автора");
    fields->addRow("Название на японском", title);
    fields->addRow("Кружок", circle);
    fields->addRow("Автор", author);
    fields->addRow("Подтверждения", sources);
    fields->addRow(replace);
    result->setEnabled(false);
    layout->addWidget(result);
    auto* row = new QHBoxLayout;
    auto* cancel = makeButton("Закрыть", [&] { dialog.reject(); });
    auto* save = makeButton("Сохранить правки", {}, "edit", "primary");
    save->setEnabled(false);
    save->setAutoDefault(false);
    row->addStretch();
    row->addWidget(cancel);
    row->addWidget(save);
    layout->addLayout(row);

    BackgroundTask* worker = nullptr;
    core::CoverHint hint;
    QObject::connect(profile, &QComboBox::currentIndexChanged, &dialog,
                     [=](int index) { recognize->setEnabled(index >= 0); });
    QObject::connect(recognize, &QPushButton::clicked, &dialog, [&] {
        if (worker || profile->currentIndex() < 0) return;
        const auto key = profile->currentData().toString();
        const bool allowDl = online && dl->isChecked(), allowEh = online && eh->isChecked();
        auto work = [item, key, allowDl, allowEh](core::Store& store, const ProgressFn&,
                                                const CheckCancelFn& check) -> std::any {
            core::VisionSession session(core::visionPair(core::selectLocalModel(key)), check);
            const bool allowed = !store.getOr("config", {}).asObject().value(u"offline_only").toBool() &&
                core::isExternalNetworkAllowed(store.getOr("ai_assistant", {}).asObject());
            return core::readCover(item, [&](const QImage& image, const QString& prompt, const core::VisionCheck& stop) {
                return session.ask(image, prompt, stop);
            }, allowed && allowDl, allowed && allowEh, check);
        };
        options->setEnabled(false);
        result->setEnabled(false);
        save->setEnabled(false);
        recognize->setEnabled(false);
        replace->setChecked(false);
        cancel->setText("Отменить");
        status->setText("Проверяем модель и читаем страницы…");
        worker = new BackgroundTask(db, "Распознавание обложки", {}, 0, std::move(work), &dialog);
        QObject::connect(worker, &QThread::finished, &dialog, [&] {
            auto* finished = worker;
            worker = nullptr;
            finished->deleteLater();
            options->setEnabled(true);
            recognize->setEnabled(true);
            cancel->setText("Закрыть");
            if (finished->hasError() || finished->wasCancelled()) {
                status->setText(finished->wasCancelled() ? QStringLiteral("Отменено.") : finished->errorMessage());
                return;
            }
            hint = std::any_cast<core::CoverHint>(finished->result());
            title->setText(hint.titleJp);
            circle->setText(hint.circle);
            author->setText(hint.author);
            sources->setPlainText(hint.evidence.join('\n'));
            result->setEnabled(true);
            save->setEnabled(!window.isPreview());
            status->setText(window.isPreview() ? "Предпросмотр. Сохранение отключено." :
                            "Проверьте и при необходимости исправьте данные. Пустые поля можно оставить как есть.");
        });
        worker->start();
    });
    QObject::connect(save, &QPushButton::clicked, &dialog, [&] {
        if (worker || window.isPreview() || !window.hasOpenProfile() || db != window.activeDbPath()) return;
        hint.titleJp = title->text().trimmed();
        hint.circle = circle->text().trimmed();
        hint.author = author->text().trimmed();
        try {
            core::applyCoverHint(*window.store(), item, hint, replace->isChecked());
            window.refreshFromStore();
            dialog.accept();
        } catch (const std::exception& e) {
            status->setText(QString::fromUtf8(e.what()));
        }
    });
    dialog.exec();
    if (worker) {
        worker->requestInterruption();
        worker->wait();
    }
}

}  // namespace mma::ui

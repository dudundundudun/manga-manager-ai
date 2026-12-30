#include "ui/analysis_queue.hpp"
#include "ui/main_window.hpp"
#include "ui/vision_work.hpp"
#include "core/ai_cluster.hpp"
#include "core/analysis_queue.hpp"

#include <QCheckBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QTimer>
#include <atomic>
#include <memory>

namespace mma::ui {

void showAnalysisQueue(MainWindow& window, const std::vector<core::Item>& selected) {
    if (selected.empty() || !window.hasOpenProfile()) return;
    auto& store = *window.store();
    const bool offline = window.config().offlineOnly ||
        !core::isExternalNetworkAllowed(store.getOr("ai_assistant", {}).asObject());
    bool canResume = false;
    auto paused = std::make_shared<std::atomic_bool>(false);
    VisionWork dialog(&window, store, "Очередь анализа");
    dialog.resize(650, 480);
    dialog.body->addWidget(makeLabel(QStringLiteral("Выбрано работ: %1").arg(selected.size()), "title"));
    dialog.body->addWidget(makeLabel(
        "Сначала проверим отпечатки и цветность страниц. Для уточнения данных можно разрешить поиск "
        "в каталогах, а затем распознавание на этом ПК.", "muted", true));
    auto* sites = new QHBoxLayout;
    sites->addWidget(makeLabel(offline ? "Сеть отключена" : "Разрешить поиск в сети"));
    auto* dlsite = new QCheckBox("DLsite");
    auto* ehentai = new QCheckBox("E-Hentai");
    sites->addWidget(dlsite);
    sites->addWidget(ehentai);
    dialog.body->addLayout(sites);
    auto* profile = dialog.profiles();
    profile->insertItem(0, "Без распознавания по обложке", QString());
    profile->setCurrentIndex(0);
    auto* commands = new QHBoxLayout;
    auto* start = makeButton("Начать с выбранных работ", {}, "scan", "primary");
    auto* resume = makeButton("Продолжить очередь");
    auto* pause = makeButton("Пауза", {}, "pause");
    commands->addWidget(start);
    commands->addWidget(resume);
    commands->addWidget(pause);
    dialog.body->addLayout(commands);
    auto* summary = makeLabel({}, "muted", true);
    summary->setTextFormat(Qt::PlainText);
    dialog.body->addWidget(summary);
    auto* progress = new QProgressBar;
    progress->setFormat("%v из %m");
    dialog.body->addWidget(progress);
    auto* results = new QPlainTextEdit;
    results->setReadOnly(true);
    results->setPlaceholderText("Здесь появятся результаты анализа по работам.");
    dialog.body->addWidget(results, 1);

    auto showReport = [&](const core::AnalysisReport& report) {
        static const QMap<QString, QString> states{
            {"done", "Анализ завершён."}, {"paused", "Очередь приостановлена."},
            {"vpn", "Каталог недоступен. Проверьте VPN и продолжите очередь."},
            {"cancelled", "Анализ отменён."}, {"running", "Осталась незавершённая очередь."},
            {"error", "Произошла ошибка анализа."}};
        canResume = report.total > 0 && report.state != "done" && report.state != "cancelled";
        summary->setText(report.total > 0 ? states.value(report.state, "Очередь сохранена.") : QString());
        progress->setRange(0, qMax(1, report.total));
        progress->setValue(report.done);
        progress->setVisible(report.total > 0);
        results->setPlainText(report.lines.join('\n'));
    };
    auto controls = [&](bool running) {
        dlsite->setEnabled(!offline && !running);
        ehentai->setEnabled(!offline && !running);
        profile->setEnabled(!running);
        start->setEnabled(!running && !window.isPreview());
        resume->setEnabled(!running && canResume && !window.isPreview());
        pause->setEnabled(running);
    };
    showReport(core::analysisStatus(store));
    controls(false);
    if (window.isPreview()) dialog.status->setText("Запуск анализа доступен в обычном режиме.");
    QObject::connect(pause, &QPushButton::clicked, &dialog, [=] {
        paused->store(true);
        pause->setEnabled(false);
        summary->setText("Остановимся после текущей операции.");
    });

    // VisionWork delivers success via callback, and reports cancellation and
    // exceptions separately. Poll saved state so live progress and results stay visible.
    auto* completion = new QTimer(&dialog);
    QObject::connect(completion, &QTimer::timeout, &dialog, [&] {
        const auto report = core::analysisStatus(store);
        if (dialog.busy()) {
            if (report.total > 0) {
                progress->setRange(0, report.total);
                progress->setValue(report.done);
                progress->show();
            }
            results->setPlainText(report.lines.join('\n'));
            return;
        }
        completion->stop();
        showReport(report);
        controls(false);
    });
    auto launch = [&](bool continuing) {
        if (dialog.busy() || window.isPreview()) return;
        if (!continuing && canResume && QMessageBox::question(&dialog, "Сменить очередь",
                "Заменить незавершённую очередь выбранными работами?", QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No) != QMessageBox::Yes) return;
        const core::AnalysisOptions options{!offline && dlsite->isChecked(), !offline && ehentai->isChecked(),
                                            profile->currentData().toString()};
        paused->store(false);
        controls(true);
        summary->setText("Чтобы продолжить позднее, нажмите «Пауза» и дождитесь сохранения.");
        if (!continuing) {
            progress->setRange(0, qMax(1, int(selected.size()) * 3));
            progress->setValue(0);
            progress->show();
            results->clear();
        }
        dialog.run("Запускаем анализ…", [selected, options, continuing, paused](
                core::Store& db, const ProgressFn& notify, const CheckCancelFn& check) -> std::any {
            return core::runAnalysis(db, selected, options, continuing,
                [paused] { return paused->load(); }, check, notify);
        }, [&](const std::any& value) {
            completion->stop();
            showReport(std::any_cast<const core::AnalysisReport&>(value));
            controls(false);
        });
        completion->start(120);
    };
    QObject::connect(start, &QPushButton::clicked, &dialog, [&] { launch(false); });
    QObject::connect(resume, &QPushButton::clicked, &dialog, [&] { launch(true); });
    dialog.exec();
}
}  // namespace mma::ui

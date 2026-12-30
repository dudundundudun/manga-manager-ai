#include "ui/miko_dialog.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"
#include "core/diagnostics.hpp"
#include "core/miko_client.hpp"
#include "core/miko_copy.hpp"
#include "core/miko_job.hpp"
#include "core/miko_return.hpp"
#include "core/miko_private.hpp"
#include "core/miko_queue.hpp"
#include "core/ai_cluster.hpp"

#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QSpinBox>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <optional>

namespace mma::ui {
namespace {
using core::QueueAction;

struct Selection {
    core::Item original;
    QString workspace, studio, lang;
    QStringList excluded;
    quint16 port;
    bool offline;
};

struct OpenResult {
    core::MikoCopy copy;
    core::MikoServer server;
    core::MikoJob job;
};

class MikoDialog final : public QDialog {
public:
    MikoDialog(MainWindow& window, const core::Item& item, const QString& editionLang, QWidget* parent)
        : QDialog(parent), window_(window), item_(item) {
        setWindowTitle(QStringLiteral("Передать на перевод · Miko"));
        setMinimumWidth(560);
        auto* layout = new QVBoxLayout(this);
        auto* title = makeLabel(item.title + "  ·  " + QString::number(item.pages.size()) + " стр.", "title", true);
        title->setTextFormat(Qt::PlainText);
        layout->addWidget(title);
        layout->addWidget(makeLabel("Miko получит отдельную копию. Открытие редактора не запускает перевод и не гарантирует локальную обработку.", "muted", true));
        controls_ = new QWidget(this);
        auto* rows = new QFormLayout(controls_);
        rows->setContentsMargins(0, 10, 0, 10);
        auto directory = [&](const QString& label, const QString& stored, const QString& hint) {
            auto* edit = new QLineEdit(stored);
            edit->setPlaceholderText(hint);
            auto* row = new QHBoxLayout;
            row->addWidget(edit);
            row->addWidget(makeButton("Выбрать…", [this, edit, label] {
                const auto path = QFileDialog::getExistingDirectory(this, label, edit->text());
                if (!path.isEmpty()) edit->setText(QDir::toNativeSeparators(path));
            }));
            rows->addRow(label, row);
            return edit;
        };
        auto& store = *window.store();
        workspace_ = directory("Копии глав", store.getOr("miko.workspace", {}).toString(), "Пустая папка вне библиотеки и профиля");
        studio_ = directory("Папка Miko", store.getOr("miko.studio", {}).toString(), "Необязательно, только для запуска студии");
        port_ = new QSpinBox;
        port_->setRange(1, 65535);
        port_->setValue(int(store.getOr("miko.port", 8000).toInt64()));
        rows->addRow("Порт на этом ПК", port_);
        lang_ = new QComboBox;
        lang_->addItem("Русский", "ru");
        lang_->addItem("Английский", "en");
        lang_->addItem("Ромадзи", "romaji");
        const auto preferred = editionLang.isEmpty() ? store.getOr("miko.lang", "ru").toString() : editionLang.toLower();
        lang_->setCurrentIndex(qMax(0, lang_->findData(preferred)));
        rows->addRow("Язык перевода", lang_);
        auto* editor = new QHBoxLayout;
        editor->addWidget(makeButton("Открыть редактор Miko", [this] { openEditor(); }, "eye", "primary"));
        editor->addWidget(makeButton("Проверить перевод", [this] { checkTranslation(); }, "scan"));
        rows->addRow(editor);
        rows->addRow(makeLabel("Очередь перевода", "section"));
        auto* models = new QHBoxLayout;
        model_ = new QComboBox;
        model_->setEditable(true);
        model_->setInsertPolicy(QComboBox::NoInsert);
        model_->lineEdit()->setPlaceholderText("Выберите из списка или введите ID");
        models->addWidget(model_, 1);
        models->addWidget(makeButton("Получить список", [this] { loadModels(); }));
        rows->addRow("Обработчик", models);
        auto* privacy = new QHBoxLayout;
        local_ = new QCheckBox("Только на этом ПК");
        local_->setChecked(true);
        local_->setEnabled(!selection().offline);
        privacy->addWidget(local_);
        privacy->addWidget(makeButton("Проверить приватный режим", [this] {
            run("Проверяем режим Miko без передачи главы…", [port = quint16(port_->value())](
                    core::Store&, const ProgressFn&, const CheckCancelFn& check) -> std::any {
                return core::requireMikoLock(core::probeMiko(port, check));
            }, [this](const std::any& value) {
                const auto& lock = std::any_cast<const core::MikoLock&>(value);
                status_->setText("Miko гарантирует локальную обработку. Модель — " + lock.model +
                                 ". Перед запуском условия будут проверены ещё раз. Перевод не запущен.");
            });
        }));
        rows->addRow(privacy);
        auto* commands = new QHBoxLayout;
        auto command = [this, commands](const QString& text, QueueAction action) {
            auto* button = makeButton(text, [this, action] { queueCommand(action); });
            commands->addWidget(button);
            return button;
        };
        start_ = command("Начать перевод", QueueAction::Start);
        refresh_ = command("Обновить", QueueAction::Refresh);
        stop_ = command("Остановить", QueueAction::Stop);
        recover_ = command("Возобновить", QueueAction::Recover);
        rows->addRow(commands);
        progress_ = makeLabel({}, "muted", true);
        progress_->setTextFormat(Qt::PlainText);
        progress_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        rows->addRow(progress_);
        poll_.setSingleShot(true);
        connect(&poll_, &QTimer::timeout, this, [this] { queueCommand(QueueAction::Refresh); });
        auto* actions = new QHBoxLayout;
        read_ = makeButton("Читать перевод", [this] {
            if (edition_) window_.openReader(*edition_);
        }, "book", "primary");
        build_ = makeButton("В сборку", [this] {
            if (!edition_) return;
            window_.sendToBuilder({*edition_});
            accept();
        }, "build");
        actions->addWidget(read_);
        actions->addWidget(build_);
        rows->addRow(actions);
        resetTranslation();
        layout->addWidget(controls_);
        status_ = makeLabel("Если Miko не запущена, укажите папку с miko-studio-rs.exe. Manager проверит студию перед открытием.", "muted", true);
        status_->setTextFormat(Qt::PlainText);
        status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(status_);
        auto* buttons = new QHBoxLayout;
        copy_ = makeButton("Скопировать путь для «Путь»", [this] {
            QApplication::clipboard()->setText(preparedPath_);
            status_->setText("Путь скопирован. В Miko нажмите «Путь» и вставьте его.");
        });
        copy_->hide();
        buttons->addWidget(copy_);
        buttons->addStretch();
        buttons->addWidget(makeButton("Закрыть", [this] { reject(); }));
        layout->addLayout(buttons);
        auto invalidate = [this] {
            poll_.stop();
            pollingCopy_.reset();
            resetTranslation();
            preparedPath_.clear();
            copy_->hide();
            status_->setText("Откройте главу в Miko или проверьте сохранённые страницы для выбранного языка.");
        };
        connect(lang_, &QComboBox::currentIndexChanged, this, invalidate);
        connect(lang_, &QComboBox::currentIndexChanged, this, [this] { restoreQueue(); });
        connect(port_, &QSpinBox::valueChanged, this, invalidate);
        connect(port_, &QSpinBox::valueChanged, model_, &QComboBox::clear);
        connect(workspace_, &QLineEdit::textChanged, this, invalidate);
        restoreQueue();
    }

    ~MikoDialog() override {
        poll_.stop();
        if (task_) {
            task_->requestInterruption();
            task_->wait();
        }
    }

private:
    Selection selection() {
        const auto& cfg = window_.config();
        return {item_, workspace_->text().trimmed(), studio_->text().trimmed(), lang_->currentData().toString(),
                cfg.sources + cfg.harvesterRoots + QStringList{cfg.target, window_.homeDir()}, quint16(port_->value()),
                cfg.offlineOnly || !core::isExternalNetworkAllowed(window_.store()->getOr("ai_assistant", {}).asObject())};
    }

    void run(const QString& title, TaskWorkFn work, std::function<void(const std::any&)> completed) {
        if (task_) return;
        poll_.stop();
        resetTranslation();
        controls_->setEnabled(false);
        copy_->hide();
        status_->setText(title);
        task_ = new BackgroundTask(window_.activeDbPath(), title, {}, 0, std::move(work), this);
        connect(task_, &QThread::finished, this, [this, completed = std::move(completed)] {
            auto* finished = task_;
            task_ = nullptr;
            finished->deleteLater();
            controls_->setEnabled(true);
            if (finished->hasError()) {
                restoreQueue();
                status_->setText(finished->errorMessage());
            } else if (!finished->wasCancelled()) completed(finished->result());
        });
        task_->start();
    }

    void loadModels() {
        run("Запрашиваем список обработчиков Miko…", [port = quint16(port_->value())](
                core::Store&, const ProgressFn&, const CheckCancelFn& check) -> std::any {
            return core::probeMiko(port, check).health.value(u"models").asArray();
        }, [this](const std::any& value) {
            model_->clear();
            for (const auto& row : std::any_cast<const core::JsonArray&>(value)) {
                if (!row.isObject()) continue;
                const auto& obj = row.asObject();
                const auto id = obj.value(u"id").toString().trimmed();
                const auto name = obj.value(u"name").toString().trimmed();
                if (!id.isEmpty() && obj.value(u"installed").toBool() && model_->findData(id) < 0) {
                    model_->addItem(name.isEmpty() || name == id ? id : name + " · " + id, id);
                }
            }
            model_->setCurrentIndex(-1);
            model_->clearEditText();
            status_->setText(model_->count() ? "Выберите обработчик. Перевод начнётся только по вашей команде."
                                            : "Студия не прислала список. Укажите ID обработчика вручную.");
        });
    }

    void restoreQueue() {
        saved_ = core::savedMikoRun(*window_.store(), item_.uid, lang_->currentData().toString());
        showQueue();
    }

    bool showQueue() {
        static const QMap<QString, QString> descriptions{
            {"starting", "Запуск"}, {"running", "Идёт перевод"}, {"stopping", "Останавливаем перевод"},
            {"waiting", "Студия занята. Глава ожидает"}, {"partial", "Переведена часть главы"},
            {"stopped", "Перевод остановлен"}, {"error", "Ошибка перевода"}, {"completed", "Перевод завершён"},
            {"recoverable", "Можно возобновить перевод"}, {"verified", "Все страницы проверены"}};
        const auto state = saved_ ? saved_->status : QString();
        const bool active = state == "starting" || state == "running" || state == "stopping" || state == "waiting";
        const bool interrupted = state == "partial" || state == "stopped" || state == "error";
        start_->setEnabled((!saved_ || interrupted || state == "verified") && !item_.offline);
        refresh_->setEnabled(saved_.has_value() && !item_.offline);
        const bool hasRun = saved_ && !saved_->id.isEmpty();
        stop_->setEnabled(hasRun && state != "verified" && state != "completed" && state != "stopped");
        recover_->setEnabled(hasRun && (state == "recoverable" || interrupted) && !item_.offline);
        progress_->setVisible(saved_.has_value());
        if (saved_) {
            const auto& q = *saved_;
            const auto line = descriptions.value(state, "Состояние неизвестно. Нажмите «Обновить»");
            progress_->setText(QStringLiteral("%1  ·  %2 из %3 стр.  ·  %4  ·  %5")
                .arg(line).arg(q.done).arg(q.total).arg(q.local ? "На этом ПК" : "Обычный режим").arg(q.model)
                + (q.id.isEmpty() ? QString() : "\nЗадание " + q.id));
        }
        return active;
    }

    void queueCommand(QueueAction action) {
        if (task_) return;
        const auto s = selection();
        const bool start = action == QueueAction::Start;
        if (!start && !saved_) return;
        const bool local = start ? local_->isChecked() : saved_->local;
        const auto typed = model_->currentText().trimmed();
        const int chosen = model_->findText(typed);
        const auto model = !start ? saved_->model : (chosen < 0 ? typed : model_->itemData(chosen).toString());
        if (start && model.isEmpty()) {
            status_->setText("Выберите обработчик перевода или введите его ID.");
            return;
        }
        if (action != QueueAction::Stop && s.workspace.isEmpty()) {
            status_->setText("Укажите папку для копий глав.");
            return;
        }
        if (!local && (start || action == QueueAction::Recover)) {
            if (s.offline || local_->isChecked()) {
                status_->setText("Это задание использует обычный режим. В приватном режиме его возобновить нельзя.");
                return;
            }
            if (QMessageBox::question(this, "Перевод в обычном режиме",
                    "Miko может отправить страницы в облачный сервис. Разрешить перевод этой главы?",
                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        }
        // Progress polls never need to hash the whole archive. inspectMiko
        // revalidates the source and work copy before accepting any result.
        using Progress = std::pair<core::QueueRun, core::MikoCopy>;
        run("Проверяем очередь Miko…", [s, action, model, local, cached = pollingCopy_](core::Store& store, const ProgressFn&,
                const CheckCancelFn& check) -> std::any {
            const auto server = core::probeMiko(s.port, check);
            core::MikoCopy copy;
            if (action == QueueAction::Refresh && cached) {
                copy = *cached;
            } else if (action != QueueAction::Stop) {
                copy = core::prepareMikoCopy(s.original, s.workspace, s.excluded, check);
                store.set("miko.lang", s.lang);
                store.set("miko.workspace", s.workspace);
                store.set("miko.port", int(s.port));
            }
            return Progress{core::mikoQueue(store, s.original, copy, server, s.lang, action, model, local, check), copy};
        }, [this, action](const std::any& value) {
            const auto& progress = std::any_cast<const Progress&>(value);
            saved_ = progress.first;
            if (action != QueueAction::Stop) pollingCopy_ = progress.second;
            const bool active = showQueue();
            if (saved_->result) presentReturn(*saved_->result);
            else status_->setText(active && action != QueueAction::Stop
                ? "Закрытие этого окна не останавливает перевод в Miko."
                : "Нажмите «Обновить», чтобы сверить состояние задания со студией.");
            if (active && action != QueueAction::Stop) poll_.start(4000);
        });
    }

    void resetTranslation() {
        edition_.reset();
        read_->hide();
        build_->hide();
    }

    void presentReturn(const core::MikoReturn& result) {
        window_.refreshFromStore();
        const auto count = QStringLiteral("Готово страниц %1 из %2. ").arg(result.ready).arg(result.total);
        if (!result.edition || result.total <= 0 || result.ready != result.total) {
            status_->setText(count + "Сохраните остальные страницы в Miko и повторите проверку.");
            return;
        }
        edition_ = result.edition;
        read_->show();
        build_->show();
        status_->setText(count + "Перевод добавлен в библиотеку как отдельное издание. Оригинал сохранён.");
    }

    void checkTranslation() {
        const auto s = selection();
        if (s.workspace.isEmpty()) {
            status_->setText("Выберите папку с копиями глав, которую использовали для перевода.");
            return;
        }
        run("Проверяем страницы перевода…", [s](core::Store& store, const ProgressFn&, const CheckCancelFn& check) -> std::any {
            store.set("miko.lang", s.lang);
            const auto server = core::probeMiko(s.port, check);
            const auto copy = core::prepareMikoCopy(s.original, s.workspace, s.excluded, check);
            store.set("miko.workspace", s.workspace);
            store.set("miko.port", int(s.port));
            return core::inspectMiko(store, s.original, copy, server, s.lang, check);
        }, [this](const std::any& value) {
            presentReturn(std::any_cast<const core::MikoReturn&>(value));
        });
    }

    void openEditor() {
        const auto s = selection();
        if (s.workspace.isEmpty()) {
            status_->setText("Сначала выберите отдельную папку для копий глав.");
            return;
        }
        run("Готовим страницы и проверяем Miko…", [s](core::Store& store, const ProgressFn&, const CheckCancelFn& check) -> std::any {
            auto copy = core::prepareMikoCopy(s.original, s.workspace, s.excluded, check);
            auto server = core::connectMiko(s.port, s.studio, check);
            store.set("miko.workspace", s.workspace);
            store.set("miko.studio", s.studio);
            store.set("miko.port", int(server.port));
            store.set("miko.lang", s.lang);
            // The editor is independent of the translation queue. In offline
            // mode leave any folder handoff to the user.
            auto job = s.offline ? core::MikoJob{core::mikoUiUrl(server), {}, {}, s.lang}
                                 : core::requestMikoOpening(server, copy, s.lang, check);
            return OpenResult{copy, server, job};
        }, [this](const std::any& value) {
            const auto& result = std::any_cast<const OpenResult&>(value);
            port_->setValue(result.server.port);
            const auto url = core::mikoUiUrl(result.server);
            const bool opened = QDesktopServices::openUrl(QUrl(result.job.url));
            preparedPath_ = result.copy.folder;
            if (opened && !result.job.token.isEmpty()) {
                run("Ждём подтверждение открытия главы…", [result](core::Store&, const ProgressFn&, const CheckCancelFn& check) -> std::any {
                    return core::confirmMikoOpening(result.server, result.job, result.copy, check);
                }, [this](const std::any& ack) {
                    if (std::any_cast<bool>(ack))
                        status_->setText("Глава открыта в Miko. Язык — " + lang_->currentText() + ". Перевод не запущен.");
                    else {
                        status_->setText("Открытие не подтверждено. Выберите папку вручную через «Путь» в Miko.");
                        copy_->show();
                    }
                });
                return;
            }
            copy_->show();
            status_->setText((opened ? QStringLiteral("Редактор открыт. ") : QStringLiteral("Откройте %1. ").arg(url))
                             + "Ручной режим. Скопируйте путь и введите его через «Путь» в Miko. Выберите язык перевода в студии.");
        });
    }

    MainWindow& window_;
    core::Item item_;
    QWidget* controls_;
    QLineEdit *workspace_, *studio_;
    QSpinBox* port_;
    QComboBox* lang_;
    QComboBox* model_;
    QCheckBox* local_;
    QPushButton *start_, *refresh_, *stop_, *recover_;
    QLabel* progress_;
    QTimer poll_;
    std::optional<core::QueueRun> saved_;
    std::optional<core::MikoCopy> pollingCopy_;
    QLabel* status_;
    QPushButton* copy_;
    QPushButton *read_, *build_;
    std::optional<core::Item> edition_;
    QString preparedPath_;
    BackgroundTask* task_ = nullptr;
};
}  // namespace

void showMikoDialog(MainWindow& window, const core::Item& item, QWidget* parent) {
    if (!window.hasOpenProfile() || window.isPreview() || window.isDemo()) {
        QMessageBox::information(parent, "Miko", "Выберите доступную главу в обычном режиме библиотеки.");
        return;
    }
    const auto originalUid = item.xml.value(u"miko_original").toString();
    const auto* original = &item;
    if (!originalUid.isEmpty()) {
        const auto& items = window.items();
        const auto it = std::find_if(items.begin(), items.end(), [&](const core::Item& candidate) {
            return candidate.uid == originalUid && !candidate.xml.contains(u"miko_original");
        });
        if (it == items.end()) {
            QMessageBox::information(parent, "Miko", "Оригинал этой главы недоступен. Проверьте папку источника.");
            return;
        }
        original = &*it;
    }
    MikoDialog dialog(window, *original, originalUid.isEmpty() ? QString() : item.lang, parent);
    dialog.exec();
}
}  // namespace mma::ui

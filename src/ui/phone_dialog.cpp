#include "ui/phone_dialog.hpp"

#include "core/ai_cluster.hpp"
#include "core/diagnostics.hpp"
#include "core/parser.hpp"
#include "core/phone_qr.hpp"
#include "ui/main_window.hpp"
#include "ui/style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QPixmap>
#include <QSet>
#include <QVBoxLayout>

#include <algorithm>

namespace mma::ui {
namespace {

int countPlanOutputPages(const core::JsonObject& plan) {
    int total = 0;
    if (const auto* inputs = plan.find(QStringLiteral("inputs")); inputs != nullptr && inputs->isArray()) {
        for (const auto& srcVal : inputs->asArray()) {
            if (!srcVal.isObject()) continue;
            if (const auto* pages = srcVal.asObject().find(QStringLiteral("pages"));
                pages != nullptr && pages->isArray()) {
                total += static_cast<int>(pages->asArray().size());
            }
        }
    }
    return total;
}

QString formatRemaining(int seconds) {
    const int clamped = std::max(0, seconds);
    return QStringLiteral("%1:%2")
        .arg(clamped / 60, 2, 10, QLatin1Char('0'))
        .arg(clamped % 60, 2, 10, QLatin1Char('0'));
}

}  // namespace

PhoneDialog::PhoneDialog(MainWindow& window,
                         const core::JsonObject& initialPlan,
                         TransportFactory transportFactory,
                         core::PhoneSession::Clock clock,
                         QWidget* parent)
    : QDialog(parent),
      window_(window),
      dbPath_(window.activeDbPath()),
      session_(
          transportFactory ? transportFactory() : core::makePhoneTransport(),
          [this]() -> bool {
              if (isOfflineBlocked()) return false;
              if (session_.active() || !activePlans_.empty()) {
                  return areActivePlansStillValid();
              }
              return true;
          },
          std::move(clock)) {
    setWindowTitle(QStringLiteral("Читать на телефоне · Домашний Wi-Fi, QR и OPDS"));
    setMinimumWidth(560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    root->addWidget(makeLabel(
        QStringLiteral("Доступ по домашнему Wi-Fi выключен по умолчанию. "
                       "Телефон и планшет получают только выбранные сборники, обложки и страницы — "
                       "без доступа к путям на диске, настройкам и остальной библиотеке."),
        QStringLiteral("muted"), true, this));

    auto* formCard = makeCard(this);
    auto* form = new QFormLayout(formCard);
    form->setContentsMargins(14, 12, 14, 12);
    form->setSpacing(8);

    scopeCombo_ = new QComboBox(formCard);
    scopeCombo_->addItem(QStringLiteral("Один выбранный сборник"), QStringLiteral("single"));
    scopeCombo_->addItem(QStringLiteral("Несколько выбранных сборников…"), QStringLiteral("selected"));
    scopeCombo_->addItem(QStringLiteral("Вся коллекция готовых сборников"), QStringLiteral("all"));
    scopeCombo_->setCurrentIndex(0);
    form->addRow(QStringLiteral("Что открыть:"), scopeCombo_);

    bookCombo_ = new QComboBox(formCard);
    bookCombo_->setPlaceholderText(QStringLiteral("Выберите готовый сборник…"));
    form->addRow(QStringLiteral("Сборник:"), bookCombo_);

    worksList_ = new QListWidget(formCard);
    worksList_->setMaximumHeight(120);
    worksList_->setVisible(false);
    form->addRow(QStringLiteral("Выбранные:"), worksList_);

    publishAllConfirmCheck_ = new QCheckBox(
        QStringLiteral("Явно подтверждаю публикацию всей коллекции готовых сборников в этом сеансе"),
        formCard);
    publishAllConfirmCheck_->setChecked(false);
    publishAllConfirmCheck_->setVisible(false);
    form->addRow(QString(), publishAllConfirmCheck_);

    auto* netRow = new QHBoxLayout();
    netRow->setContentsMargins(0, 0, 0, 0);
    netRow->setSpacing(6);
    networkCombo_ = new QComboBox(formCard);
    networkCombo_->setPlaceholderText(QStringLiteral("Выберите домашнюю сеть…"));
    refreshNetworksBtn_ = makeButton(
        QStringLiteral("Обновить"),
        [this]() { refreshNetworks(); },
        QStringLiteral("reset"), QStringLiteral("flat"),
        QStringLiteral("Проверить доступные частные сети Wi-Fi и Ethernet"),
        formCard);
    netRow->addWidget(networkCombo_, 1);
    netRow->addWidget(refreshNetworksBtn_);
    form->addRow(QStringLiteral("Домашняя сеть:"), netRow);

    minutesCombo_ = new QComboBox(formCard);
    minutesCombo_->addItem(QStringLiteral("5 минут"), 5);
    minutesCombo_->addItem(QStringLiteral("15 минут"), 15);
    minutesCombo_->addItem(QStringLiteral("30 минут"), 30);
    minutesCombo_->addItem(QStringLiteral("60 минут"), 60);
    minutesCombo_->setCurrentIndex(1);  // 15 minutes default
    form->addRow(QStringLiteral("Срок доступа:"), minutesCombo_);

    opdsCheck_ = new QCheckBox(
        QStringLiteral("Включить каталог OPDS 1.2 / OPDS-PSE (для Panels, KOReader и др.)"),
        formCard);
    opdsCheck_->setChecked(false);
    opdsCheck_->setToolTip(QStringLiteral(
        "По умолчанию выключено. Panels (iOS/iPadOS) поддерживает OPDS 1.2 + OPDS-PSE + Basic Auth. "
        "В Mihon (Android) нет встроенного общего OPDS — используйте браузер телефона по QR."));
    form->addRow(QStringLiteral("Каталог OPDS:"), opdsCheck_);

    root->addWidget(formCard);

    auto* qrCard = makeCard(this);
    auto* ql = new QVBoxLayout(qrCard);
    ql->setContentsMargins(14, 12, 14, 12);
    ql->setSpacing(8);

    statusLabel_ = makeLabel({}, QStringLiteral("title"), true, qrCard);
    statusLabel_->setTextFormat(Qt::PlainText);
    ql->addWidget(statusLabel_);

    addressLabel_ = makeLabel({}, QStringLiteral("muted"), true, qrCard);
    addressLabel_->setTextFormat(Qt::PlainText);
    ql->addWidget(addressLabel_);

    syncStatusLabel_ = makeLabel({}, QStringLiteral("muted"), true, qrCard);
    syncStatusLabel_->setTextFormat(Qt::PlainText);
    syncStatusLabel_->setVisible(false);
    ql->addWidget(syncStatusLabel_);

    auto* opdsRow = new QHBoxLayout();
    opdsRow->setContentsMargins(0, 0, 0, 0);
    opdsRow->setSpacing(8);
    opdsInfoLabel_ = makeLabel({}, QStringLiteral("muted"), true, qrCard);
    opdsInfoLabel_->setTextFormat(Qt::PlainText);
    opdsInfoLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    opdsInfoLabel_->setVisible(false);
    copyOpdsUrlBtn_ = makeButton(
        QStringLiteral("Копировать URL OPDS"),
        [this]() {
            const QByteArray url = session_.opdsUrl();
            if (!url.isEmpty()) {
                if (QClipboard* cb = QApplication::clipboard()) {
                    cb->setText(QString::fromLatin1(url));
                }
            }
        },
        {}, QStringLiteral("flat"), {}, qrCard);
    copyOpdsUrlBtn_->setVisible(false);
    opdsRow->addWidget(opdsInfoLabel_, 1);
    opdsRow->addWidget(copyOpdsUrlBtn_, 0, Qt::AlignTop);
    ql->addLayout(opdsRow);

    qrLabel_ = new QLabel(qrCard);
    qrLabel_->setAlignment(Qt::AlignCenter);
    qrLabel_->setFixedSize(270, 270);
    qrLabel_->setScaledContents(false);
    qrLabel_->setVisible(false);
    ql->addWidget(qrLabel_, 0, Qt::AlignHCenter);

    errorLabel_ = makeLabel({}, QStringLiteral("warning"), true, qrCard);
    errorLabel_->setTextFormat(Qt::PlainText);
    errorLabel_->setVisible(false);
    ql->addWidget(errorLabel_);

    root->addWidget(qrCard);

    auto* actions = new QHBoxLayout();
    actions->setSpacing(8);
    startBtn_ = makeButton(
        QStringLiteral("Открыть доступ"),
        [this]() { (void)startSharing(); },
        {}, QStringLiteral("primary"),
        QStringLiteral("Открыть временный ограниченный сеанс и показать одноразовый QR-код"),
        this);
    stopBtn_ = makeButton(
        QStringLiteral("Отозвать доступ"),
        [this]() { revokeSharing(); },
        {}, QStringLiteral("flat"),
        QStringLiteral("Немедленно завершить сеанс и закрыть соединения телефона"),
        this);
    auto* closeBtn = makeButton(
        QStringLiteral("Закрыть"),
        [this]() { reject(); },
        {}, QStringLiteral("flat"), {}, this);
    actions->addWidget(startBtn_);
    actions->addWidget(stopBtn_);
    actions->addStretch(1);
    actions->addWidget(closeBtn);
    root->addLayout(actions);

    connect(scopeCombo_, &QComboBox::currentIndexChanged, this, [this](int) {
        if (currentScope() != QStringLiteral("all")) {
            publishAllConfirmCheck_->setChecked(false);
        }
        errorLabel_->clear();
        errorLabel_->setVisible(false);
        updateUi();
    });
    connect(bookCombo_, &QComboBox::currentIndexChanged, this, [this](int) {
        errorLabel_->clear();
        errorLabel_->setVisible(false);
        updateUi();
    });
    connect(worksList_, &QListWidget::itemChanged, this, [this](QListWidgetItem*) {
        errorLabel_->clear();
        errorLabel_->setVisible(false);
        updateUi();
    });
    connect(publishAllConfirmCheck_, &QCheckBox::toggled, this, [this](bool) {
        errorLabel_->clear();
        errorLabel_->setVisible(false);
        updateUi();
    });
    connect(networkCombo_, &QComboBox::currentIndexChanged, this, [this](int) {
        errorLabel_->clear();
        errorLabel_->setVisible(false);
        updateUi();
    });
    connect(&session_, &core::PhoneSession::stateChanged, this, [this]() {
        if (!session_.active()) {
            activePlans_.clear();
            uiTimer_.stop();
        }
        updateUi();
    });
    connect(&session_, &core::PhoneSession::progressSynced, this, [this](const QString&, int) {
        window_.refreshReadingStates();
        updateUi();
    });
    connect(&window_, &MainWindow::phoneAccessPolicyChanged, this, &PhoneDialog::onPolicyChanged);

    core::PhoneProgressHooks hooks;
    hooks.load = [this](const QString& seriesId, const core::Item& item) -> core::PhoneProgressState {
        if (window_.isClosing() || !window_.hasOpenProfile() || window_.activeDbPath() != dbPath_) return {};
        return core::makeStorePhoneProgressHooks(*window_.store()).load(seriesId, item);
    };
    hooks.save = [this](const QString& seriesId,
                        const core::Item& item,
                        int pageIndexZeroBased,
                        qint64 baseSyncRev,
                        bool force,
                        qint64 nowSec) -> core::ReadingSyncResult {
        if (window_.isClosing() || !window_.hasOpenProfile() || window_.activeDbPath() != dbPath_) return {};
        return core::makeStorePhoneProgressHooks(*window_.store())
            .save(seriesId, item, pageIndexZeroBased, baseSyncRev, force, nowSec);
    };
    session_.setProgressHooks(std::move(hooks));

    uiTimer_.setInterval(1000);
    connect(&uiTimer_, &QTimer::timeout, this, [this]() {
        if (!session_.active()) {
            uiTimer_.stop();
            return;
        }
        if (session_.remainingSeconds() <= 0 || isOfflineBlocked() || !areActivePlansStillValid()) {
            revokeSharing();
            return;
        }
        updateUi();
    });

    reloadActivePlans(initialPlan.value(QStringLiteral("series")).toString());
    refreshNetworks();
    updateUi();
}

PhoneDialog::~PhoneDialog() {
    revokeSharing();
}

bool PhoneDialog::isOfflineBlocked() const {
    if (window_.isClosing() || !window_.hasOpenProfile() || window_.activeDbPath() != dbPath_) {
        return true;
    }
    if (window_.config().offlineOnly) {
        return true;
    }
    const auto aiVal = window_.store()->getOr(QStringLiteral("ai_assistant"), {});
    return aiVal.isObject() && !core::isExternalNetworkAllowed(aiVal.asObject());
}

bool PhoneDialog::isPlanActiveInStore(const core::JsonObject& plan) const {
    if (window_.isClosing() || !window_.hasOpenProfile() || window_.activeDbPath() != dbPath_) {
        return false;
    }
    const QString sid = plan.value(QStringLiteral("series")).toString();
    const QString seal = plan.value(QStringLiteral("seal")).toString();
    if (sid.isEmpty() || seal.isEmpty()) {
        return false;
    }
    const auto activePlans = window_.store()->active();
    const auto it = activePlans.constFind(sid);
    return it != activePlans.constEnd() &&
           it.value().value(QStringLiteral("seal")).toString() == seal;
}

bool PhoneDialog::areActivePlansStillValid() const {
    if (activePlans_.empty()) return false;
    for (const auto& plan : activePlans_) {
        if (!isPlanActiveInStore(plan)) return false;
    }
    return true;
}

QString PhoneDialog::currentScope() const {
    return scopeCombo_ ? scopeCombo_->currentData().toString() : QStringLiteral("single");
}

void PhoneDialog::reloadActivePlans(const QString& preferredSeries) {
    QSet<QString> checkedSeries;
    for (int i = 0; i < worksList_->count(); ++i) {
        if (const auto* item = worksList_->item(i); item && item->checkState() == Qt::Checked) {
            checkedSeries.insert(item->data(Qt::UserRole).toString());
        }
    }
    if (checkedSeries.isEmpty() && !preferredSeries.isEmpty()) {
        checkedSeries.insert(preferredSeries);
    }

    plans_.clear();
    if (!window_.isClosing() && window_.hasOpenProfile() && window_.activeDbPath() == dbPath_) {
        const auto activeMap = window_.store()->active();
        plans_.reserve(static_cast<std::size_t>(activeMap.size()));
        for (auto it = activeMap.constBegin(); it != activeMap.constEnd(); ++it) {
            plans_.push_back(it.value());
        }
        std::sort(plans_.begin(), plans_.end(), [](const core::JsonObject& a, const core::JsonObject& b) {
            const QString aa = core::casefold(a.value(QStringLiteral("author")).toString());
            const QString ba = core::casefold(b.value(QStringLiteral("author")).toString());
            if (aa != ba) return aa < ba;
            return core::casefold(a.value(QStringLiteral("title")).toString()) <
                   core::casefold(b.value(QStringLiteral("title")).toString());
        });
    }

    const QSignalBlocker bGuard(bookCombo_);
    const QSignalBlocker lGuard(worksList_);
    bookCombo_->clear();
    worksList_->clear();
    int matchIdx = -1;
    for (int i = 0; i < static_cast<int>(plans_.size()); ++i) {
        const auto& plan = plans_[static_cast<std::size_t>(i)];
        const QString sid = plan.value(QStringLiteral("series")).toString();
        const QString title = plan.value(QStringLiteral("title")).toString();
        const int pages = countPlanOutputPages(plan);
        const QString label = QStringLiteral("%1 (%2 стр.)").arg(title).arg(pages);
        bookCombo_->addItem(label, sid);
        if (!preferredSeries.isEmpty() && sid == preferredSeries) {
            matchIdx = i;
        }
        auto* listItem = new QListWidgetItem(label, worksList_);
        listItem->setData(Qt::UserRole, sid);
        listItem->setFlags(listItem->flags() | Qt::ItemIsUserCheckable);
        listItem->setCheckState(checkedSeries.contains(sid) ? Qt::Checked : Qt::Unchecked);
    }
    bookCombo_->setCurrentIndex(matchIdx);
    publishAllConfirmCheck_->setText(
        QStringLiteral("Явно подтверждаю публикацию всей коллекции готовых сборников (%1) в этом сеансе")
            .arg(plans_.size()));
}

void PhoneDialog::refreshNetworks() {
    if (session_.active()) {
        return;
    }
    const auto previous = selectedNetwork();
    networks_ = session_.networks();

    const QSignalBlocker guard(networkCombo_);
    networkCombo_->clear();
    int matchIdx = -1;
    for (int i = 0; i < networks_.size(); ++i) {
        const auto& net = networks_.at(i);
        networkCombo_->addItem(
            QStringLiteral("%1 — %2/%3").arg(net.label, net.address.toString()).arg(net.prefixLength));
        if (previous.has_value() && net == *previous) {
            matchIdx = i;
        }
    }
    networkCombo_->setCurrentIndex(matchIdx);
    updateUi();
}

std::vector<core::JsonObject> PhoneDialog::selectedPlans() const {
    const QString scope = currentScope();
    if (scope == QStringLiteral("single")) {
        const int idx = bookCombo_->currentIndex();
        if (idx >= 0 && static_cast<std::size_t>(idx) < plans_.size()) {
            return {plans_[static_cast<std::size_t>(idx)]};
        }
        return {};
    }
    if (scope == QStringLiteral("selected")) {
        std::vector<core::JsonObject> out;
        for (int i = 0; i < worksList_->count() && static_cast<std::size_t>(i) < plans_.size(); ++i) {
            if (worksList_->item(i)->checkState() == Qt::Checked) {
                out.push_back(plans_[static_cast<std::size_t>(i)]);
            }
        }
        return out;
    }
    if (scope == QStringLiteral("all")) {
        return publishAllConfirmCheck_->isChecked() ? plans_ : std::vector<core::JsonObject>{};
    }
    return {};
}

std::optional<core::PhoneNetwork> PhoneDialog::selectedNetwork() const {
    const int idx = networkCombo_->currentIndex();
    if (idx < 0 || idx >= networks_.size()) {
        return std::nullopt;
    }
    return networks_.at(idx);
}

bool PhoneDialog::startSharing() {
    errorLabel_->clear();
    errorLabel_->setVisible(false);

    if (isOfflineBlocked()) {
        errorLabel_->setText(QStringLiteral("Включён режим «Только офлайн на этом ПК» — доступ по Wi-Fi отключён."));
        errorLabel_->setVisible(true);
        updateUi();
        return false;
    }
    if (currentScope() == QStringLiteral("all") && !publishAllConfirmCheck_->isChecked()) {
        errorLabel_->setText(
            QStringLiteral("Публикация всей коллекции требует явного подтверждения галочкой."));
        errorLabel_->setVisible(true);
        updateUi();
        return false;
    }
    const auto chosen = selectedPlans();
    if (chosen.empty()) {
        errorLabel_->setText(QStringLiteral("Выберите хотя бы один готовый сборник."));
        errorLabel_->setVisible(true);
        updateUi();
        return false;
    }
    for (const auto& plan : chosen) {
        if (!isPlanActiveInStore(plan)) {
            errorLabel_->setText(QStringLiteral("Выбранный сборник изменился или удалён. Обновите список."));
            errorLabel_->setVisible(true);
            updateUi();
            return false;
        }
    }
    const auto net = selectedNetwork();
    if (!net.has_value()) {
        errorLabel_->setText(QStringLiteral("Явно выберите домашнюю сеть Wi-Fi или Ethernet."));
        errorLabel_->setVisible(true);
        updateUi();
        return false;
    }
    const int minutes = minutesCombo_->currentData().toInt();
    core::PhoneSessionOptions opts;
    opts.enableOpds = opdsCheck_->isChecked();
    activePlans_ = chosen;
    try {
        session_.start(chosen, *net, minutes, opts);
    } catch (const std::exception& exc) {
        activePlans_.clear();
        errorLabel_->setText(QString::fromUtf8(exc.what()));
        errorLabel_->setVisible(true);
        updateUi();
        return false;
    }
    uiTimer_.start();
    updateUi();
    return true;
}

void PhoneDialog::revokeSharing() {
    uiTimer_.stop();
    activePlans_.clear();
    session_.stop();
    updateUi();
}

void PhoneDialog::onPolicyChanged() {
    if (session_.active()) {
        if (!isOfflineBlocked() && areActivePlansStillValid()) {
            return;
        }
        revokeSharing();
    }
    const QString prevSeries = bookCombo_->currentData().toString();
    reloadActivePlans(prevSeries);
    refreshNetworks();
    updateUi();
}

void PhoneDialog::done(int result) {
    revokeSharing();
    QDialog::done(result);
}

void PhoneDialog::closeEvent(QCloseEvent* event) {
    revokeSharing();
    QDialog::closeEvent(event);
}

void PhoneDialog::updateUi() {
    const bool offline = isOfflineBlocked();
    const bool active = session_.active();
    const bool canPick = !active && !offline;
    const QString scope = currentScope();

    bookCombo_->setVisible(scope == QStringLiteral("single"));
    worksList_->setVisible(scope == QStringLiteral("selected"));
    publishAllConfirmCheck_->setVisible(scope == QStringLiteral("all"));

    scopeCombo_->setEnabled(canPick && !plans_.empty());
    bookCombo_->setEnabled(canPick && !plans_.empty());
    worksList_->setEnabled(canPick && !plans_.empty());
    publishAllConfirmCheck_->setEnabled(canPick && !plans_.empty());
    networkCombo_->setEnabled(canPick && !networks_.isEmpty());
    minutesCombo_->setEnabled(canPick);
    opdsCheck_->setEnabled(canPick);
    refreshNetworksBtn_->setEnabled(canPick);
    startBtn_->setEnabled(canPick && !selectedPlans().empty() && selectedNetwork().has_value());
    stopBtn_->setEnabled(active);

    if (active) {
        const int rem = session_.remainingSeconds();
        if (rem <= 0) {
            revokeSharing();
            return;
        }
        const int sharedCount = session_.sharedBookCount();
        const QByteArray inv = session_.invitation();
        if (!inv.isEmpty()) {
            const QImage qrImg = core::phoneQr(inv);
            qrLabel_->setPixmap(QPixmap::fromImage(qrImg));
            qrLabel_->setVisible(!qrImg.isNull());
            statusLabel_->setText(
                QStringLiteral("Отсканируйте QR-код на телефоне · сборников: %1 · осталось %2")
                    .arg(sharedCount)
                    .arg(formatRemaining(rem)));
            const qsizetype cut = inv.indexOf("/#");
            const QByteArray base = cut > 0 ? inv.left(cut) : QByteArray{};
            addressLabel_->setText(
                QStringLiteral("Сеть: %1 · одноразовый код встроен в QR · только выбранные сборники (%2)")
                    .arg(QString::fromLatin1(base))
                    .arg(sharedCount));
        } else {
            qrLabel_->clear();
            qrLabel_->setVisible(false);
            statusLabel_->setText(
                QStringLiteral("Телефон подключён · одноразовый QR использован · осталось %1")
                    .arg(formatRemaining(rem)));
            addressLabel_->setText(
                QStringLiteral("Передаются только выбранные сборники (%1) — без путей, настроек и остальной библиотеки.")
                    .arg(sharedCount));
        }

        if (session_.opdsEnabled()) {
            opdsInfoLabel_->setText(QStringLiteral(
                "OPDS 1.2 / OPDS-PSE: %1\n"
                "Логин: %2  ·  Пароль сеанса: %3\n"
                "Panels (iOS/iPadOS): OPDS 1.2 + OPDS-PSE + Basic Auth. "
                "Mihon (Android): нет встроенного общего OPDS — откройте браузер по QR.\n"
                "Клиенты только с OPDS (Panels в режиме OPDS, KOReader, Moon+) не возвращают прогресс на ПК "
                "(передаётся только начальная подсказка pse:lastRead).")
                                        .arg(QString::fromLatin1(session_.opdsUrl()),
                                             QString::fromLatin1(session_.opdsUsername()),
                                             QString::fromLatin1(session_.opdsPassword())));
            opdsInfoLabel_->setVisible(true);
            copyOpdsUrlBtn_->setVisible(true);
        } else {
            opdsInfoLabel_->clear();
            opdsInfoLabel_->setVisible(false);
            copyOpdsUrlBtn_->setVisible(false);
        }

        QStringList syncLines;
        if (session_.progressSyncSeen()) {
            syncLines.append(QStringLiteral("Синхронизация прогресса с ПК: обновлено (%1)")
                                 .arg(session_.lastSyncSummary()));
        } else if (session_.paired()) {
            syncLines.append(QStringLiteral(
                "Синхронизация прогресса с ПК: активна (браузер возвращает позицию по изданию и ревизии)."));
        }
        if (session_.opdsOnlyClientSeen()) {
            syncLines.append(QStringLiteral(
                "Подключён клиент только с OPDS: позиция чтения с этого клиента на ПК не возвращается."));
        } else if (syncLines.isEmpty() && session_.opdsEnabled()) {
            syncLines.append(QStringLiteral(
                "Браузер по QR и поддерживающие клиенты возвращают прогресс на ПК; клиенты только с OPDS — только чтение."));
        }
        syncStatusLabel_->setText(syncLines.join(QLatin1Char('\n')));
        syncStatusLabel_->setVisible(!syncLines.isEmpty());
        return;
    }

    qrLabel_->clear();
    qrLabel_->setVisible(false);
    opdsInfoLabel_->clear();
    opdsInfoLabel_->setVisible(false);
    copyOpdsUrlBtn_->setVisible(false);
    syncStatusLabel_->clear();
    syncStatusLabel_->setVisible(false);
    addressLabel_->setText(
        QStringLiteral("Доступ к путям, настройкам и остальной библиотеке полностью закрыт."));
    if (offline) {
        statusLabel_->setText(
            QStringLiteral("Включён режим «Только офлайн на этом ПК» — доступ по Wi-Fi отключён."));
    } else if (plans_.empty()) {
        statusLabel_->setText(
            QStringLiteral("Доступ выключен. Нет готовых сборников для чтения."));
    } else if (networks_.isEmpty()) {
        statusLabel_->setText(
            QStringLiteral("Доступ выключен. Подходящая домашняя сеть Wi-Fi/Ethernet не найдена."));
    } else {
        statusLabel_->setText(
            QStringLiteral("Доступ выключен. Явно выберите домашнюю сеть и нажмите «Открыть доступ»."));
    }
}

}  // namespace mma::ui

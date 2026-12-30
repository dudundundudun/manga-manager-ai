#include "ui/region_dialog.hpp"
#include "ui/vision_work.hpp"
#include "core/region.hpp"
#include <QPlainTextEdit>

namespace mma::ui {
void showRegionDialog(QWidget* parent, core::Store* store, const core::Item& item, int page, const QRect& region) {
    if (!store || region.isEmpty()) return;
    VisionWork dialog(parent, *store, "Перевести реплику");
    dialog.body->addWidget(makeLabel("Модель получит только выделенную область на этом ПК. Перевод сохранится в профиле.", "muted", true));
    auto* profile = dialog.profiles();
    auto* lang = new QComboBox;
    lang->addItem("Японский → русский", "ja");
    lang->addItem("Английский → русский", "en");
    if (item.lang.toLower().startsWith("en")) lang->setCurrentIndex(1);
    dialog.body->addWidget(lang);
    auto* result = new QPlainTextEdit;
    result->setReadOnly(true);
    dialog.body->addWidget(result,1);
    dialog.body->addWidget(makeButton("Перевести выделение", [&] {
        if (dialog.busy()) return;
        result->clear();
        dialog.run("Проверяем кеш и модель…", [item,page,region,model=profile->currentData().toString(),
            source=lang->currentData().toString()](core::Store& db,const ProgressFn&,const CheckCancelFn& check) -> std::any {
            const auto pair = core::visionPair(core::selectLocalModel(model));
            return core::translateRegion(db,item,page,region,source,pair.fingerprint,
                [&](const QImage& image,const QString& prompt,const CheckCancelFn& stop) {
                    return core::VisionSession(pair,stop).ask(image,prompt,stop);
                }, check);
        }, [&](const std::any& response) {
            const auto& text = std::any_cast<const core::RegionTranslation&>(response);
            result->setPlainText(text.original + "\n\n" + text.russian);
            dialog.status->setText(text.cached ? "Открыто из кеша" : "Перевод сохранён локально");
        });
    }, "sparkle", "primary"));
    dialog.exec();
}
}  // namespace mma::ui

#pragma once

#include <QApplication>
#include <QString>

namespace mma::ui {

struct SmokeTestReport {
    int exitCode = 0;
    bool publishedFileExists = false;
    bool targetRemainedEmpty = false;
    bool logCleanAndClosed = false;
    QString logText;
    QString errorMessage;
};

/// Run full offline self-test inside a fresh temporary profile (never touches user DB or library).
/// Mirrors Python `smoke.py`:
/// - normal mode (`preview == false`): demoscan -> builder queue (3 RU chapters «После дождя») ->
///   offline catalog match -> publish -> verify `<target>/Аки Мори/После дождя/001.png` ->
///   clean `manager.log` with `Обход завершён`, `event=session.end`, and zero `[ERROR]`.
/// - preview mode (`preview == true`): same workflow without publishing, asserting 0 files in target.
SmokeTestReport runSmokeTestDetailed(QApplication& app, bool preview = false);

/// Convenience entry point returning exact process exit code (0 = pass, 2..8 = specific failure).
int runSmokeTest(QApplication& app, bool preview = false);

}  // namespace mma::ui

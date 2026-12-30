#include "core/mcp_server.hpp"
#include "core/version.hpp"

#include <QCoreApplication>

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(QString::fromUtf8(mma::kAppName));
    app.setApplicationVersion(mma::appDisplayVersion(false));

    const QString dbPath = mma::core::parseMcpDbArgs(app.arguments());
    return mma::core::serveMcpStdio(dbPath);
}

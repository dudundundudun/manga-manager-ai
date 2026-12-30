#pragma once

#include "core/builder.hpp"

namespace mma::core {

/// Export a verified publication in page-map order to a new, standalone PDF.
/// Never replaces a file or changes the publication, source pages or registry.
void exportPublishedPdf(const JsonObject& plan, const QString& target,
                        const ProgressCallback& progress = {}, const CancelCheck& check = {});

}  // namespace mma::core

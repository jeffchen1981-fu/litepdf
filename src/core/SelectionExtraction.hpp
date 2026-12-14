#pragma once

// core::SelectionExtraction -- the data the background text extractor (#258,
// SearchSession) hands back. Its own header (plan ruling 4), so DocumentView.hpp
// can name these types without including SearchSession.hpp. Pure data.

#include "core/TextSelection.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace litepdf::core {

// #258 D11. Running until the generation ends: Completed once its last page is
// stored, Failed when a throw escaped a step (absorbing). A cancelled
// generation records nothing.
enum class ExtractionEnd { Running, Completed, Failed };

// What one take_extracted() returns.
struct ExtractedBatch {
    std::uint64_t generation = 0;                    // the last start_extraction's
    std::vector<std::pair<int, PageSpan>> spans;     // in landing order
    ExtractionEnd end = ExtractionEnd::Running;      // ruling 5: reported once
};

}  // namespace litepdf::core

#include "core/edition.hpp"

#include <atomic>

namespace iao {

namespace {
std::atomic<bool> g_force_free{false};
}

Edition currentEdition() noexcept {
#if defined(PIXELTRUNK_EDITION_FREE)
    return Edition::Free;
#else
    return g_force_free.load(std::memory_order_relaxed) ? Edition::Free : Edition::Pro;
#endif
}

bool isPro() noexcept { return currentEdition() == Edition::Pro; }

bool featureAvailable(ProFeature) noexcept { return isPro(); }

const char* editionName() noexcept { return isPro() ? "Pro" : "Free"; }

const char* proFeatureName(ProFeature f) noexcept {
    switch (f) {
    case ProFeature::EngineIntegration: return "Godot, Unity and Unreal integration";
    case ProFeature::SendToEngine: return "Sending assets into engine projects";
    case ProFeature::FloatingBrowser: return "The floating mini browser";
    case ProFeature::AdvancedDragDrop: return "Drag-and-drop onto engines and collections";
    case ProFeature::EngineSync: return "Engine sync";
    case ProFeature::OnlineBackup: return "Online drives (backup, browse, download and restore)";
    case ProFeature::SmartSearch: return "Smart search (describe it or show a picture)";
    case ProFeature::BlenderToUnreal: return "Converting Blender files for Unreal Engine";
    }
    return "This feature";
}

void forceFreeEditionForTesting(bool on) noexcept { g_force_free.store(on, std::memory_order_relaxed); }

}  // namespace iao

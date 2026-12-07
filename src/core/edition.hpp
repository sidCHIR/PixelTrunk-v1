#pragma once

namespace iao {

// PixelTrunk ships in two editions built from the same code (CMake: -DPIXELTRUNK_EDITION=FREE|PRO).
//
// Free: asset organization, the redesigned UI, 3D model and audio previews, the extra game formats,
//       importing and exporting (folder or ZIP).
// Pro:  everything in Free, plus Godot / Unity / Unreal integration, sending assets straight into engine projects,
//       the floating mini browser, drag-and-drop onto engines and collections, engine sync and online backup.
enum class Edition { Free, Pro };

enum class ProFeature {
    EngineIntegration,   // link Godot / Unity / Unreal projects
    SendToEngine,        // direct importing into an engine project
    FloatingBrowser,
    AdvancedDragDrop,    // drop onto engines, collections, the tray
    EngineSync,
    OnlineBackup,
    SmartSearch,         // H11: offline visual and text search
    BlenderToUnreal,     // convert .blend files to Unreal-ready FBX with the user's Blender
};

Edition currentEdition() noexcept;
bool isPro() noexcept;
bool featureAvailable(ProFeature f) noexcept;
const char* editionName() noexcept;      // "Free" / "Pro"
const char* proFeatureName(ProFeature f) noexcept;

// Tests only: a Pro build can be run as Free to exercise the gating. A Free build can never be raised to Pro.
void forceFreeEditionForTesting(bool on) noexcept;

}  // namespace iao

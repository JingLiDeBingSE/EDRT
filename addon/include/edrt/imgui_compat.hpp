#pragma once

// reshade_overlay.hpp is written against ReShade's bundled ImGui (docking branch): its declarations
// for DockSpace / SetNextWindowClass use ImGuiDockNodeFlags / ImGuiWindowClass, while the bundled
// imgui.h is official master (1.92.5) and lacks these docking-branch types.
// We never call these two functions; we only need the function-table declarations to compile,
// so minimal types suffice:
//   * ImGuiDockNodeFlags is just a typedef for int in the docking branch;
//   * ImGuiWindowClass only appears as a pointer, so a forward declaration is enough.
// If imgui.h is ever switched to the docking version, drop this header's inclusion.
typedef int ImGuiDockNodeFlags;
struct ImGuiWindowClass;

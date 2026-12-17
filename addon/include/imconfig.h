// Dear ImGui build configuration for the vendored imgui.h (1.92.5).
//
// imgui.h includes "imconfig.h" unconditionally; we only need the declarations here because
// every ImGui::* call goes through ReShade's exported imgui_function_table at runtime.
// All options stay at their defaults, which is what ReShade's own ImGui build uses.
// Do not add layout-affecting options here without matching ReShade's build.
#pragma once

// Built-in action declarations. IDs use stable object names; display text is independent.
// Register new tool controls here so a fresh profile can bind them before opening the tool.
#include "cc/ui/KeyBindings.h"
#include "cc/ui/FeatureDialog.h"
#include <QAction>
#include <QRegularExpression>

namespace cc::ui {
void KeyBindings::seedBuiltins()
{
    // Register these before the first pending move, including on a fresh workstation.
    seedControl("window/capture_position", "Capture Position", "position:revert", "Revert", "button", {});
    seedControl("window/capture_position", "Capture Position", "position:capture", "Capture Position", "button", {});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:background", "Background", "choice", {"Pure white", "Pure black", "Current background"});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:views", "Capture", "choice", {"Active view", "All views"});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:grid", "Include visible grid", "check", {});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:refresh", "Refresh preview", "button", {});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:copy", "Copy Image", "button", {});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:save", "Save PNG...", "button", {});
    seedControl("dialog/screenshot", "Screenshot", "screenshot:close", "Close", "button", {});
    seedControl("tool/accessibility_analysis", "Accessibility Analysis", "analysis:close", "Close", "button", {});
    seedControl("tool/accessibility_analysis", "Accessibility Analysis", "analysis:direction", "Direction", "choice", {"+Z", "-Z", "+Y", "-Y", "+X", "-X", "Picked Face"});
    seedControl("tool/accessibility_analysis", "Accessibility Analysis", "analysis:keep", "Keep", "check", {});
    seedControl("tool/accessibility_analysis", "Accessibility Analysis", "analysis:value", "Value", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:choose", "Choose Color...", "button", {});
    seedControl("tool/appearance", "Appearance", "appearance:close", "Close", "button", {});
    seedControl("tool/appearance", "Appearance", "appearance:hex", "Color", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:preset", "Finish Preset", "choice", {"Custom", "Polished Steel", "Brushed Metal", "Matte Plastic", "Carbon Fiber"});
    seedControl("tool/appearance", "Appearance", "appearance:roughness", "Roughness", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:metallic", "Metallic", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:texture_scale", "Texture Tile Size", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:texture_rotation", "Texture Rotation", "value", {});
    seedControl("tool/appearance", "Appearance", "appearance:texture", "Load Texture", "button", {});
    seedControl("tool/appearance", "Appearance", "appearance:remove_texture", "Remove Texture", "button", {});
    seedControl("tool/appearance", "Appearance", "appearance:export_skin", "Export Skin Template", "button", {});
    seedControl("tool/appearance", "Appearance", "appearance:import_skin", "Import Painted Skin", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:use_finish", "Use Selected Body's Finish", "check", {});
    seedControl("tool/center_of_mass", "Center of Mass", "command:bodies", "Bodies", "button", {});
    seedControl("tool/center_of_mass", "Center of Mass", "mass:close", "Close", "button", {});
    seedControl("tool/configurations", "Configurations", "config:activate", "Activate", "button", {});
    seedControl("tool/configurations", "Configurations", "config:add", "Add", "button", {});
    seedControl("tool/configurations", "Configurations", "config:add_column", "Add column", "button", {});
    seedControl("tool/configurations", "Configurations", "config:close", "Close", "button", {});
    seedControl("tool/configurations", "Configurations", "config:column", "Column", "choice", {});
    seedControl("tool/configurations", "Configurations", "config:delete", "Delete", "button", {});
    seedControl("tool/configurations", "Configurations", "config:name", "Name", "value", {});
    seedControl("tool/configurations", "Configurations", "config:remove_column", "Remove column", "button", {});
    seedControl("tool/configurations", "Configurations", "config:tree", "Tree", "list", {});
    seedControl("tool/curvature_comb_analysis", "Curvature Comb Analysis", "comb:close", "Close", "button", {});
    seedControl("tool/curvature_comb_analysis", "Curvature Comb Analysis", "comb:scale", "Comb Density", "value", {});
    seedControl("tool/curvature_comb_analysis", "Curvature Comb Analysis", "command:edges", "Edges", "button", {});
    seedControl("tool/curvature_map_analysis", "Curvature Map Analysis", "analysis:close", "Close", "button", {});
    seedControl("tool/curvature_map_analysis", "Curvature Map Analysis", "analysis:keep", "Keep", "check", {});
    seedControl("tool/curvature_map_analysis", "Curvature Map Analysis", "analysis:value", "Value", "value", {});
    seedControl("tool/derive", "Derive", "derive:list", "List", "list", {});
    seedControl("tool/derive", "Derive", "derive:ok", "Ok", "button", {});
    seedControl("tool/deviation_analysis", "Deviation Analysis", "deviation:close", "Close", "button", {});
    seedControl("tool/deviation_analysis", "Deviation Analysis", "deviation:tolerance", "Tolerance", "value", {});
    seedControl("tool/draft_analysis", "Draft Analysis", "analysis:close", "Close", "button", {});
    seedControl("tool/draft_analysis", "Draft Analysis", "analysis:direction", "Direction", "choice", {"+Z", "-Z", "+Y", "-Y", "+X", "-X", "Picked Face"});
    seedControl("tool/draft_analysis", "Draft Analysis", "analysis:keep", "Keep", "check", {});
    seedControl("tool/draft_analysis", "Draft Analysis", "analysis:value", "Value", "value", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:close", "Close", "button", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:from", "From", "value", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:joint", "Joint", "choice", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:mode", "Play", "choice", {"Once", "Back and Forth", "Loop"});
    seedControl("tool/drive_joints", "Drive Joints", "drive:play", "Play", "button", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:seconds", "Seconds", "value", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:stop", "Stop", "button", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:to", "Through To", "value", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:value", "To", "value", {});
    seedControl("tool/drive_joints", "Drive Joints", "drive:which", "Value", "choice", {});
    seedControl("tool/insert_sketch_from_assembly", "Insert Sketch from Assembly", "asmsketch:browse", "An Assembly Somewhere Else...", "button", {});
    seedControl("tool/insert_sketch_from_assembly", "Insert Sketch from Assembly", "asmsketch:list", "List", "list", {});
    seedControl("tool/insert_sketch_from_assembly", "Insert Sketch from Assembly", "asmsketch:ok", "Insert", "button", {});
    seedControl("tool/interference", "Interference", "command:bodies", "Bodies", "button", {});
    seedControl("tool/interference", "Interference", "interference:close", "Close", "button", {});
    seedControl("tool/interference", "Interference", "interference:compute", "Compute", "button", {});
    seedControl("tool/interference", "Interference", "interference:exact", "Exact Volumes", "check", {});
    seedControl("tool/interference", "Interference", "interference:results", "Results", "list", {});
    seedControl("tool/interference", "Interference", "interference:show_allowed", "Show Allowed Overlaps", "check", {});
    seedControl("tool/interference", "Interference", "interference:within_parts", "Include Parts' Own Bodies", "check", {});
    seedControl("tool/measure", "Measure", "measure:close", "Close", "button", {});
    seedControl("tool/measure", "Measure", "measure:filter", "Select", "choice", {"Geometry", "Body"});
    seedControl("tool/measure", "Measure", "measure:precision", "Precision", "choice", {"0", "0.0", "0.00", "0.000", "0.0000", "0.00000", "0.000000"});
    seedControl("tool/measure", "Measure", "measure:restart", "Restart Selection", "button", {});
    seedControl("tool/minimum_radius_analysis", "Minimum Radius Analysis", "analysis:close", "Close", "button", {});
    seedControl("tool/minimum_radius_analysis", "Minimum Radius Analysis", "analysis:keep", "Keep", "check", {});
    seedControl("tool/minimum_radius_analysis", "Minimum Radius Analysis", "analysis:value", "Value", "value", {});
    seedControl("tool/motion_link", "Motion Link", "link:a", "Joint 1", "choice", {});
    seedControl("tool/motion_link", "Motion Link", "link:b", "Joint 2", "choice", {});
    seedControl("tool/motion_link", "Motion Link", "link:ratio", "Ratio", "value", {});
    seedControl("tool/parts_list", "Parts List", "bom:close", "Close", "button", {});
    seedControl("tool/parts_list", "Parts List", "bom:export", "Export CSV...", "button", {});
    seedControl("tool/parts_list", "Parts List", "bom:tree", "Tree", "list", {});
    seedControl("tool/physical_material", "Physical Material", "command:bodies", "Bodies", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:apply", "Apply", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:clear", "Remove Material", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:close", "Close", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:list", "List", "list", {});
    seedControl("tool/physical_material", "Physical Material", "material:new_add", "Add Material", "button", {});
    seedControl("tool/physical_material", "Physical Material", "material:new_color", "Color", "value", {});
    seedControl("tool/physical_material", "Physical Material", "material:new_density", "Density (g/cm3)", "value", {});
    seedControl("tool/physical_material", "Physical Material", "material:new_name", "New Name", "value", {});
    seedControl("tool/physical_material", "Physical Material", "material:new_remove", "Remove Own Material", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:break", "Break Link", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:close", "Close", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:find_missing", "Find Missing in Folder…", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:list", "List", "list", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:locate", "Locate File…", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:open", "Open", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:pin", "Pin / Unpin", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:update", "Update", "button", {});
    seedControl("tool/reference_manager", "Reference Manager", "refs:update_all", "Update All", "button", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:autostart", "Start With CleanCAD", "check", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:close", "Close", "button", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:folder", "Open Folder", "button", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:list", "List", "list", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:refresh", "Refresh", "button", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:run", "Run / Start", "button", {});
    seedControl("tool/scripts_and_add_ins", "Scripts and Add-ins", "scripts:stop", "Stop", "button", {});
    seedControl("tool/section_analysis", "Section Analysis", "command:plane", "Plane", "button", {});
    seedControl("tool/section_analysis", "Section Analysis", "command:section_planes", "Section Planes", "button", {});
    seedControl("tool/section_analysis", "Section Analysis", "section:distance", "Distance", "value", {});
    seedControl("tool/section_analysis", "Section Analysis", "section:flip", "Flip", "check", {});
    seedControl("tool/section_analysis", "Section Analysis", "section:offset_plane", "Distance Of", "choice", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:close", "Close", "button", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:delete", "Delete Set", "button", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:list", "List", "list", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:name", "Name", "value", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:save", "Save Selection", "button", {});
    seedControl("tool/selection_sets", "Selection Sets", "sets:select", "Select", "button", {});
    seedControl("tool/sheet_metal_check", "Sheet Metal Check", "sheetcheck:close", "Close", "button", {});
    seedControl("tool/sheet_metal_check", "Sheet Metal Check", "sheetcheck:list", "List", "list", {});
    seedControl("tool/undercut_analysis", "Undercut Analysis", "undercut:close", "Close", "button", {});
    seedControl("tool/undercut_analysis", "Undercut Analysis", "undercut:pull", "Pull", "choice", {});
    seedControl("tool/zebra_analysis", "Zebra Analysis", "analysis:close", "Close", "button", {});
    seedControl("tool/zebra_analysis", "Zebra Analysis", "analysis:keep", "Keep", "check", {});
    seedControl("tool/zebra_analysis", "Zebra Analysis", "analysis:value", "Value", "value", {});
    seedControl("tool/derive", "Derive", "derive:mirror", "Mirror", "choice", {"None", "Across YZ", "Across XZ", "Across XY"});
    seedControl("tool/section_analysis", "Section Analysis", "section:method", "Section Method", "choice", {"Planar", "Zonal"});
    seedControl("tool/cut_list", "Cut List", "bom:tree", "Members", "list");
    seedControl("tool/cut_list", "Cut List", "bom:export", "Export CSV...", "button");
    seedControl("tool/cut_list", "Cut List", "bom:close", "Close", "button");
    for (const auto& scope : {"motion_link", "section_analysis", "derive", "insert_sketch_from_assembly"}) {
        seedControl("tool/" + QString::fromLatin1(scope), QString::fromLatin1(scope), "command:ok", "OK", "button");
        seedControl("tool/" + QString::fromLatin1(scope), QString::fromLatin1(scope), "command:cancel", "Cancel", "button");
    }
    for (const QString& name : {QStringLiteral("rotation"), QStringLiteral("rotation2"), QStringLiteral("slide"),
            QStringLiteral("slide1"), QStringLiteral("slide2"), QStringLiteral("slide3"), QStringLiteral("yaw"),
            QStringLiteral("pitch"), QStringLiteral("roll")})
        for (const QString& verb : {QStringLiteral("increase"), QStringLiteral("decrease"), QStringLiteral("value")}) {
            Entry e;
            e.id = "jog/" + name + "/" + verb; e.label = verb + " joint " + name;
            e.category = tr("Selected joint jog"); e.context = "context"; e.takesValue = true;
            add(std::move(e)); // no handler until a joint is selected; the ID is bindable immediately
        }
    const auto native = [this](const QString& scope, const QString& label, const QStringList& keys) {
        Entry e;
        e.id = "activity/" + scope + "/" + slug(label); e.label = label; e.category = scope;
        e.context = "focus/" + scope; e.nativeDefault = true;
        for (const auto& key : keys) e.defaults << QKeySequence(key, QKeySequence::PortableText);
        add(std::move(e));
    };
    native("panel/drawing", "Fit drawing", {"F"});
    native("panel/drawing", "Delete selected drawing view", {"Del", "Backspace"});
    native("panel/drawing", "Cancel drawing activity", {"Esc"});
    native("panel/project", "Open selected design", {"Return", "Enter"});
    native("panel/project", "Delete selected design", {"Del"});
    native("panel/project", "Rename selected design", {"F2"});
    native("panel/project", "Close data panel", {"Esc"});
    native("panel/timeline", "Delete selected features", {"Del", "Backspace"});
    native("panel/timeline", "Clear selected features", {"Esc"});
    const QStringList common = {"Show", "Hide", "Isolate", "Exit Isolate", "Rename", "Delete", "Edit", "Edit Feature", "Edit Sketch",
        "Suppress", "Unsuppress", "Lock", "Unlock", "Drive", "Capture Position", "Revert", "Revert Position", "Ground", "Unground",
        "Open", "Update", "Break Link", "Replace Component...", "Roll History Marker Here", "Roll History Marker to End"};
    for (const QString& scope : {QStringLiteral("browser"), QStringLiteral("timeline"), QStringLiteral("view")})
        seedMenu(scope, scope + " menu", common);
    seedMenu("project:list", tr("Data Panel menu"), {"Open", "Insert into Current Design", "Rename...", "Delete...", "Show in Folder"});
    seedMenu("docTabs", tr("Document tabs"), {"Save", "Save As...", "Close", "Close Others", "Close All", "Release Agent Reservation"});
}
} // namespace cc::ui

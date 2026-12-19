#!/usr/bin/env zsh
set -euo pipefail

BUNDLE_DIR="$(cd "$(dirname "$0")" && pwd)"
LANG_DIR="$(cd "${BUNDLE_DIR}/../.." && pwd)"
LSP_BIN="${LANG_DIR}/build/vex-lsp"
JB_ROOT="${HOME}/Library/Application Support/JetBrains"
EXTRA_PROJECT=""

while (( $# > 0 )); do
    case "$1" in
        --project)
            shift
            EXTRA_PROJECT="${1:-}"
            ;;
        *)
            echo "Usage: $0 [--project /path/to/project]" >&2
            exit 1
            ;;
    esac
    shift
done

if [[ ! -d "$JB_ROOT" ]]; then
    echo "JetBrains config directory not found: $JB_ROOT" >&2
    exit 1
fi

typeset -a TARGET_DIRS
for dir in "$JB_ROOT"/IntelliJIdea*(N/) "$JB_ROOT"/IdeaIC*(N/); do
    if [[ -d "${dir}/options" ]]; then
        TARGET_DIRS+=("$dir")
    fi
done

if (( ${#TARGET_DIRS[@]} == 0 )); then
    echo "No IntelliJ IDEA config directory found under: $JB_ROOT" >&2
    exit 1
fi

if [[ ! -x "$LSP_BIN" ]]; then
    export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
    echo "Building pure C23 vex-lsp at ${LSP_BIN}..."
    cmake -S "$LANG_DIR" -B "${LANG_DIR}/build"
    cmake --build "${LANG_DIR}/build" --target vex-lsp -j 4
fi

if pgrep -x "idea" >/dev/null 2>&1; then
    echo "Warning: IntelliJ IDEA appears to be running. Quit it before running this script or it may overwrite options/*.xml on exit." >&2
fi

python3 - "$BUNDLE_DIR" "$EXTRA_PROJECT" "$LSP_BIN" "${TARGET_DIRS[@]}" <<'PY'
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

bundle_dir = Path(sys.argv[1]).resolve()
extra_project = sys.argv[2]
lsp_bin = Path(sys.argv[3]).resolve()
target_ide_dirs = [Path(p) for p in sys.argv[4:]]
workspace_root = bundle_dir.parent.parent.parent
vexlang_bin = workspace_root / "tools" / "vexlang"

def make_tool(name: str, desc: str, command: str, params: str, workdir: str) -> ET.Element:
    tool = ET.Element(
        "tool",
        {
            "name": name,
            "description": desc,
            "showInMainMenu": "true",
            "showInEditor": "true",
            "showInProject": "true",
            "showInSearchPopup": "true",
            "disabled": "false",
            "useConsole": "true",
            "showConsoleOnStdOut": "true",
            "showConsoleOnStdErr": "true",
            "synchronizeAfterRun": "true",
        },
    )
    ex = ET.SubElement(tool, "exec")
    ET.SubElement(ex, "option", {"name": "COMMAND", "value": command})
    ET.SubElement(ex, "option", {"name": "PARAMETERS", "value": params})
    ET.SubElement(ex, "option", {"name": "WORKING_DIRECTORY", "value": workdir})
    return tool

for ide_dir in target_ide_dirs:
    opts_dir = ide_dir / "options"
    tools_dir = ide_dir / "tools"
    tools_dir.mkdir(parents=True, exist_ok=True)

    # 1. Update textmate.xml preserving any existing bundles
    tm_xml = opts_dir / "textmate.xml"
    existing_bundles = {}
    if tm_xml.is_file():
        try:
            tree = ET.parse(tm_xml)
            comp = tree.getroot().find(".//component[@name='TextMateUserBundlesSettings']")
            if comp is not None and comp.text:
                data = json.loads(comp.text)
                if isinstance(data, dict) and isinstance(data.get("bundles"), dict):
                    existing_bundles = data["bundles"]
        except Exception:
            pass

    existing_bundles[str(bundle_dir)] = {
        "name": "vex lang",
        "enabled": True,
    }
    payload = json.dumps({"bundles": existing_bundles}, indent=2)
    tm_xml.write_text(
        "<application>\n"
        f"  <component name=\"TextMateUserBundlesSettings\"><![CDATA[{payload}]]></component>\n"
        "</application>\n"
    )

    # 2. Update UserDefinedLanguageServerSettings.xml for LSP4IJ preserving existing entries
    lsp_xml = opts_dir / "UserDefinedLanguageServerSettings.xml"
    root = ET.Element("application")
    comp = ET.SubElement(root, "component", {"name": "UserDefinedLanguageServerSettingsState"})
    state_opt = ET.SubElement(comp, "option", {"name": "myState"})
    map_el = ET.SubElement(state_opt, "map")

    if lsp_xml.is_file():
        try:
            old_tree = ET.parse(lsp_xml)
            old_map = old_tree.getroot().find(
                ".//component[@name='UserDefinedLanguageServerSettingsState']/option[@name='myState']/map"
            )
            if old_map is not None:
                for entry in list(old_map):
                    if entry.attrib.get("key") != "vex-lsp":
                        map_el.append(entry)
        except Exception:
            pass

    entry = ET.SubElement(map_el, "entry", {"key": "vex-lsp"})
    val = ET.SubElement(entry, "value")
    item = ET.SubElement(val, "UserDefinedLanguageServerItemSettings")
    ET.SubElement(item, "option", {"name": "serverId", "value": "vex-lsp"})
    ET.SubElement(item, "option", {"name": "serverName", "value": "vex lang (vex-lsp)"})
    ET.SubElement(item, "option", {"name": "commandLine", "value": str(lsp_bin)})
    ET.SubElement(item, "option", {"name": "workingDir", "value": str(workspace_root)})
    ET.SubElement(item, "option", {"name": "includeSystemEnvironmentVariables", "value": "true"})
    mappings_opt = ET.SubElement(item, "option", {"name": "mappings"})
    mappings_list = ET.SubElement(mappings_opt, "list")
    mapping_el = ET.SubElement(mappings_list, "ServerMappingSettings", {"languageId": "vex"})
    ft_opt = ET.SubElement(mapping_el, "option", {"name": "fileType"})
    ft_el = ET.SubElement(ft_opt, "fileType", {"name": "vex"})
    pats_opt = ET.SubElement(ft_el, "option", {"name": "patterns"})
    pats_list = ET.SubElement(pats_opt, "list")
    ET.SubElement(pats_list, "option", {"value": "*.vex"})
    ET.SubElement(pats_list, "option", {"value": "*.main"})

    ET.indent(root, space="  ")
    lsp_xml.write_text(ET.tostring(root, encoding="unicode") + "\n")

    # 3. Write global External Tools group (tools/Vex.xml) so runners work in any project
    tool_set = ET.Element("toolSet", {"name": "Vex"})
    tool_set.append(
        make_tool(
            "Vex: Run Current File",
            "Run the current .vex or .main file with vexlang",
            str(vexlang_bin),
            'run "$FilePath$"',
            "$ProjectFileDir$",
        )
    )
    tool_set.append(
        make_tool(
            "Vex: Run Current File (Debug + Sanitize)",
            "Run the current .vex or .main file with --debug --sanitize",
            str(vexlang_bin),
            'run --debug --sanitize "$FilePath$"',
            "$ProjectFileDir$",
        )
    )
    tool_set.append(
        make_tool(
            "Vex: Lint & Check Current File",
            "Lint and type-check the current .vex or .main file",
            "/bin/zsh",
            f'-c \'"{vexlang_bin}" lint "$1" && "{vexlang_bin}" check "$1"\' -- "$FilePath$"',
            "$ProjectFileDir$",
        )
    )
    tool_set.append(
        make_tool(
            "Vex: Doctor",
            "Run vexlang doctor",
            str(vexlang_bin),
            "doctor",
            str(workspace_root),
        )
    )
    ET.indent(tool_set, space="  ")
    vex_tools_xml = tools_dir / "Vex.xml"
    vex_tools_xml.write_text(ET.tostring(tool_set, encoding="unicode") + "\n")

    print(f"Updated {tm_xml}")
    print(f"Updated {lsp_xml}")
    print(f"Updated {vex_tools_xml}")

# 4. Optional: also install Shell Script Run Configurations into a target project's .idea/runConfigurations
if extra_project:
    rc_dir = Path(extra_project).expanduser().resolve() / ".idea" / "runConfigurations"
    rc_dir.mkdir(parents=True, exist_ok=True)
    configs = {
        "Vex_Run_Current_File.xml": (
            "Vex: Run Current File",
            f'"{vexlang_bin}" run "$FilePath$"',
        ),
        "Vex_Run_Current_File_Debug_Sanitize.xml": (
            "Vex: Run Current File (Debug + Sanitize)",
            f'"{vexlang_bin}" run --debug --sanitize "$FilePath$"',
        ),
        "Vex_Check_and_Lint_Current_File.xml": (
            "Vex: Lint & Check Current File",
            f'"{vexlang_bin}" lint "$FilePath$" && "{vexlang_bin}" check "$FilePath$"',
        ),
    }
    for filename, (name, script_text) in configs.items():
        comp = ET.Element("component", {"name": "ProjectRunConfigurationManager"})
        cfg = ET.SubElement(comp, "configuration", {"default": "false", "name": name, "type": "ShConfigurationType"})
        ET.SubElement(cfg, "option", {"name": "SCRIPT_TEXT", "value": script_text})
        ET.SubElement(cfg, "option", {"name": "INDEPENDENT_SCRIPT_PATH", "value": "true"})
        ET.SubElement(cfg, "option", {"name": "SCRIPT_PATH", "value": ""})
        ET.SubElement(cfg, "option", {"name": "SCRIPT_OPTIONS", "value": ""})
        ET.SubElement(cfg, "option", {"name": "INDEPENDENT_SCRIPT_WORKING_DIRECTORY", "value": "true"})
        ET.SubElement(cfg, "option", {"name": "SCRIPT_WORKING_DIRECTORY", "value": "$PROJECT_DIR$"})
        ET.SubElement(cfg, "option", {"name": "INDEPENDENT_INTERPRETER_PATH", "value": "true"})
        ET.SubElement(cfg, "option", {"name": "INTERPRETER_PATH", "value": "/bin/zsh"})
        ET.SubElement(cfg, "option", {"name": "INTERPRETER_OPTIONS", "value": ""})
        ET.SubElement(cfg, "option", {"name": "EXECUTE_IN_TERMINAL", "value": "true"})
        ET.SubElement(cfg, "option", {"name": "EXECUTE_SCRIPT_FILE", "value": "false"})
        ET.SubElement(cfg, "envs")
        ET.SubElement(cfg, "method", {"v": "2"})
        ET.indent(comp, space="  ")
        out_path = rc_dir / filename
        out_path.write_text(ET.tostring(comp, encoding="unicode") + "\n")
        print(f"Updated {out_path}")
PY

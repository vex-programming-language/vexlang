#!/usr/bin/env zsh
set -euo pipefail

BUNDLE_DIR="$(cd "$(dirname "$0")" && pwd)"
LANG_DIR="$(cd "${BUNDLE_DIR}/../.." && pwd)"
LSP_BIN="${LANG_DIR}/build/vex-lsp"
CLION_OPTS="${HOME}/Library/Application Support/JetBrains/CLion2026.3/options"

if [[ ! -d "$CLION_OPTS" ]]; then
    echo "CLion2026.3 options directory not found: $CLION_OPTS" >&2
    exit 1
fi

if [[ ! -x "$LSP_BIN" ]]; then
    export PATH="/opt/homebrew/bin:/usr/local/bin:$PATH"
    echo "Building pure C23 vex-lsp at ${LSP_BIN}..."
    cmake -S "$LANG_DIR" -B "${LANG_DIR}/build"
    cmake --build "${LANG_DIR}/build" --target vex-lsp -j 4
fi

if pgrep -x "clion" >/dev/null 2>&1; then
    echo "Warning: CLion appears to be running. Quit it before running this script or it may overwrite options/*.xml on exit." >&2
fi

python3 - "$BUNDLE_DIR" "$CLION_OPTS" "$LSP_BIN" <<'PY'
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

bundle_dir = Path(sys.argv[1]).resolve()
clion_opts = Path(sys.argv[2])
lsp_bin = Path(sys.argv[3]).resolve()
workspace_root = bundle_dir.parent.parent.parent

# 1. Update textmate.xml preserving any existing bundles
tm_xml = clion_opts / "textmate.xml"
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
lsp_xml = clion_opts / "UserDefinedLanguageServerSettings.xml"
root = ET.Element("application")
comp = ET.SubElement(root, "component", {"name": "UserDefinedLanguageServerSettingsState"})
state_opt = ET.SubElement(comp, "option", {"name": "myState"})
map_el = ET.SubElement(state_opt, "map")

if lsp_xml.is_file():
    try:
        old_tree = ET.parse(lsp_xml)
        old_map = old_tree.getroot().find(".//component[@name='UserDefinedLanguageServerSettingsState']/option[@name='myState']/map")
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

print(f"Updated {tm_xml}")
print(f"Updated {lsp_xml} -> {lsp_bin}")
PY

# vex lang Editor Support (`language/editors/vex`)

TextMate syntax highlighting, bracket/comment rules, and JetBrains/VS Code integration for **vex lang** (`.vex`, `.main`) backed by the pure C23 **`vex-lsp`** binary (`language/build/vex-lsp`).

## Contents

- `package.json`: VS Code extension manifest registering the `vex` language for `.vex` and `.main` files.
- `language-configuration.json`: bracket pairs (`{}`, `[]`, `()`, `<>`), auto-closing quotes/Javadocs, and comment rules.
- `syntaxes/vex.tmLanguage.json`: TextMate grammar (`source.vex`) highlighting primitives, SIMD types, postfix `T[]`, `{}`, `nullptr`, `**`, `::`, `...`, `#package`/`#import`/annotations, Javadoc `@param`/`@return`/`@field`, and flagging `->`, `__dunder`, and `..` outside comments/strings (mirrored in `language/compiler/vex.tmLanguage.json`).
- `language/build/vex-lsp`: pure C23 LSP server linked directly against `libvex_front.a` (zero Python runtime required) providing:
  - Live `lex -> parse -> overseer -> doctor -> check` diagnostics (`[DISCARD]`, `[UAF]`, `[DOUBLE-FREE]`, `[UNCLOSED]`, `[NULL]`, `[HOT]`, `[PKG]`, etc.)
  - Document symbols (`textDocument/documentSymbol`)
  - Hover with type signatures and Javadoc (`/** ... */`)
  - Go-to-definition (`textDocument/definition`) for `#import`, members, locals, and types
  - Signature help (`textDocument/signatureHelp`) with active parameter tracking
  - Completions (`textDocument/completion`) for `#` annotations, `.` members, and keywords/types
  - Automatic `VEX_HOME` and executable-relative `core/` + `volatile/` stdlib discovery so external projects resolve stdlib imports out of the box
- `install_clion.sh`: builds `vex-lsp` if needed and registers this bundle + `language/build/vex-lsp` (`*.vex`, `*.main`) in CLion 2026.3 (`textmate.xml` + LSP4IJ `UserDefinedLanguageServerSettings.xml`).
- `install_ij.sh`: builds `vex-lsp` if needed and registers this bundle + `language/build/vex-lsp` (`*.vex`, `*.main`) + External Tools in IntelliJ IDEA (`--project /path/to/project` also adds `.idea/runConfigurations`).

## CLion & IntelliJ IDEA Setup

Run the installer script (preserving any existing TextMate bundles and LSP4IJ servers):

```zsh
/Users/vexgraph/~vexlang/language/editors/vex/install_clion.sh
/Users/vexgraph/~vexlang/language/editors/vex/install_ij.sh
```

> **Important:** If CLion or IntelliJ IDEA was open when the installer ran, the IDE may overwrite `options/*.xml` in memory when you quit. Quit the IDE, run the installer, and reopen the IDE.

### Manual UI Setup (Fallback)

1. **Syntax Highlighting:** `Settings > Editor > TextMate Bundles` -- `+` -- select `/Users/vexgraph/~vexlang/language/editors/vex` -- `Apply`.
2. **LSP4IJ (Diagnostics, Hover, Go-to-Def, Signature Help, Completion):** `Settings > Languages & Frameworks > Language Servers` -- `+`:
   - Name: `vex lang (vex-lsp)`
   - Command: `/Users/vexgraph/~vexlang/language/build/vex-lsp`
   - Mappings -- File name patterns: `*.vex`, `*.main` (Language ID: `vex`)

## VS Code / Cursor Setup

Copy or symlink `/Users/vexgraph/~vexlang/language/editors/vex` into `~/.vscode/extensions/vex-lang` (or `~/.cursor/extensions/vex-lang`), then reload the window.

## GitHub Linguist (`.gitattributes`)

Each repository containing `.vex` files (`language/`, `core/`, and `~vexlang/`) includes a root `.gitattributes` rule:

```gitattributes
*.vex text eol=lf diff=java linguist-detectable=true linguist-language=Vex
```

GitHub Linguist requires a language to be registered in `github-linguist/linguist` (`lib/linguist/languages.yml`) before `Vex` appears in GitHub's repository language bar (`.vex` is currently unclaimed in `languages.yml`). For temporary GitHub syntax highlighting and bar counting before upstream registration, change `linguist-language=Vex` to `linguist-language=Java` or `linguist-language=C`.

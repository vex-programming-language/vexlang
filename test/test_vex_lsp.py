#!/usr/bin/env python3
import json
import os
import subprocess
import sys


def send_msg(proc, obj):
    body = json.dumps(obj).encode("utf-8")
    header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
    proc.stdin.write(header + body)
    proc.stdin.flush()


def read_msg(proc):
    headers = {}
    while True:
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError("EOF from vex-lsp")
        if line in (b"\r\n", b"\n"):
            break
        k, v = line.decode("ascii").split(":", 1)
        headers[k.strip().lower()] = v.strip()
    length = int(headers["content-length"])
    body = proc.stdout.read(length)
    return json.loads(body.decode("utf-8"))


def main():
    repo_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    lsp_bin = os.path.join(repo_root, "language", "build", "vex-lsp")
    assert os.path.exists(lsp_bin), f"missing {lsp_bin}"

    proc = subprocess.Popen(
        [lsp_bin],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )

    try:
        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {
                "rootUri": f"file://{repo_root}",
                "capabilities": {},
            },
        })
        init_res = read_msg(proc)
        assert init_res["id"] == 1
        assert init_res["result"]["serverInfo"]["name"] == "vex-lsp"
        assert init_res["result"]["capabilities"]["hoverProvider"] is True
        assert init_res["result"]["capabilities"]["definitionProvider"] is True
        assert init_res["result"]["capabilities"]["documentSymbolProvider"] is True

        send_msg(proc, {"jsonrpc": "2.0", "method": "initialized", "params": {}})

        sample_path = os.path.join(repo_root, "language", "test", "LspSample.vex")
        sample_uri = f"file://{sample_path}"
        valid_src = (
            "/** Sample counter class. */\n"
            "class LspSample {\n"
            "    struct {\n"
            "        /** Current count value. */\n"
            "        u32 count;\n"
            "    }\n"
            "\n"
            "    construct(u32 start) {\n"
            "        self.count = start;\n"
            "    }\n"
            "\n"
            "    /** Adds delta to count and returns the new value. */\n"
            "    u32 add(self, u32 delta, u32 scale) {\n"
            "        u32 step = delta * scale;\n"
            "        self.count = self.count + step;\n"
            "        return self.count;\n"
            "    }\n"
            "\n"
            "    fn main() {\n"
            "        LspSample s = LspSample(10);\n"
            "        u32 v = s.add(2, 3);\n"
            "        Console.println(v);\n"
            "    }\n"
            "}\n"
        )

        send_msg(proc, {
            "jsonrpc": "2.0",
            "method": "textDocument/didOpen",
            "params": {
                "textDocument": {
                    "uri": sample_uri,
                    "languageId": "vex",
                    "version": 1,
                    "text": valid_src,
                }
            },
        })
        diag_msg = read_msg(proc)
        assert diag_msg["method"] == "textDocument/publishDiagnostics"
        assert diag_msg["params"]["uri"] == sample_uri
        errs = [d for d in diag_msg["params"]["diagnostics"] if d["severity"] == 1]
        assert len(errs) == 0, f"expected 0 errors, got: {errs}"

        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 2,
            "method": "textDocument/documentSymbol",
            "params": {"textDocument": {"uri": sample_uri}},
        })
        sym_res = read_msg(proc)
        sym_names = [s["name"] for s in sym_res["result"]]
        assert "LspSample" in sym_names
        assert "count" in sym_names
        assert "add" in sym_names
        assert "main" in sym_names

        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 3,
            "method": "textDocument/hover",
            "params": {
                "textDocument": {"uri": sample_uri},
                "position": {"line": 20, "character": 19},
            },
        })
        hover_res = read_msg(proc)
        hover_val = hover_res["result"]["contents"]["value"]
        assert "u32 add(self, u32 delta, u32 scale)" in hover_val, hover_val
        assert "Adds delta to count" in hover_val, hover_val

        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 4,
            "method": "textDocument/definition",
            "params": {
                "textDocument": {"uri": sample_uri},
                "position": {"line": 20, "character": 19},
            },
        })
        def_res = read_msg(proc)
        assert def_res["result"]["uri"] == sample_uri
        assert def_res["result"]["range"]["start"]["line"] == 12

        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 5,
            "method": "textDocument/signatureHelp",
            "params": {
                "textDocument": {"uri": sample_uri},
                "position": {"line": 20, "character": 25},
            },
        })
        sig_res = read_msg(proc)
        assert sig_res["result"]["activeParameter"] == 1
        assert "add(" in sig_res["result"]["signatures"][0]["label"]

        broken_dot_src = valid_src.replace(
            "u32 v = s.add(2, 3);",
            "u32 v = s.",
        )
        send_msg(proc, {
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": sample_uri, "version": 2},
                "contentChanges": [{"text": broken_dot_src}],
            },
        })
        diag_broken = read_msg(proc)
        assert diag_broken["method"] == "textDocument/publishDiagnostics"
        assert len(diag_broken["params"]["diagnostics"]) > 0

        send_msg(proc, {
            "jsonrpc": "2.0",
            "id": 6,
            "method": "textDocument/completion",
            "params": {
                "textDocument": {"uri": sample_uri},
                "position": {"line": 20, "character": 18},
            },
        })
        comp_res = read_msg(proc)
        comp_labels = [c["label"] for c in comp_res["result"]]
        assert "count" in comp_labels, comp_labels
        assert "add" in comp_labels, comp_labels

        divzero_src = valid_src.replace(
            "u32 step = delta * scale;",
            "u32 step = delta / 0;",
        )
        send_msg(proc, {
            "jsonrpc": "2.0",
            "method": "textDocument/didChange",
            "params": {
                "textDocument": {"uri": sample_uri, "version": 3},
                "contentChanges": [{"text": divzero_src}],
            },
        })
        diag_dz = read_msg(proc)
        dz_errs = [d for d in diag_dz["params"]["diagnostics"] if d["severity"] == 1]
        assert len(dz_errs) >= 1, dz_errs
        assert dz_errs[0]["source"] == "vexc"

        send_msg(proc, {
            "jsonrpc": "2.0",
            "method": "textDocument/didSave",
            "params": {
                "textDocument": {"uri": sample_uri},
                "text": valid_src,
            },
        })
        diag_save = read_msg(proc)
        assert diag_save["method"] == "textDocument/publishDiagnostics"
        save_errs = [d for d in diag_save["params"]["diagnostics"] if d["severity"] == 1]
        assert len(save_errs) == 0, f"expected 0 errors after didSave, got: {save_errs}"

        send_msg(proc, {
            "jsonrpc": "2.0",
            "method": "textDocument/didClose",
            "params": {"textDocument": {"uri": sample_uri}},
        })
        diag_close = read_msg(proc)
        assert diag_close["params"]["diagnostics"] == []

        send_msg(proc, {"jsonrpc": "2.0", "id": 7, "method": "shutdown", "params": None})
        shut_res = read_msg(proc)
        assert shut_res["id"] == 7

        send_msg(proc, {"jsonrpc": "2.0", "method": "exit", "params": None})
        rc = proc.wait(timeout=5)
        assert rc == 0, f"expected exit 0, got {rc}"

        print("vex-lsp end-to-end tests: ALL PASSED (11/11 checks)")
    finally:
        if proc.poll() is None:
            proc.kill()


if __name__ == "__main__":
    main()
